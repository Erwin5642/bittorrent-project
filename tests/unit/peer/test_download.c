#include "common/compression.h"
#include "common/node.h"
#include "common/protocol.h"
#include "peer/download.h"
#include "peer/file_pipeline.h"
#include "peer/replica.h"
#include "peer/storage.h"
#include "peer/upload.h"
#include "utils/test_utils.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <arpa/inet.h>
#include <string.h>
#include <unistd.h>

/**
 * @file test_download.c
 * @brief Download tests: byte-identical round-trip, corruption and missing file.
 */

static int make_temp_file(char *path, const uint8_t *data, size_t len) {
  int fd = mkstemp(path);
  if (fd < 0)
    return 0;
  if (len > 0 && write(fd, data, len) != (ssize_t)len) {
    close(fd);
    return 0;
  }
  close(fd);
  return 1;
}

static int read_all(const char *path, uint8_t *out, size_t cap, size_t *len) {
  FILE *fp = fopen(path, "rb");
  size_t n;
  if (!fp)
    return 0;
  n = fread(out, 1, cap, fp);
  *len = n;
  fclose(fp);
  return 1;
}

/* upload_prepare + writes the metadata index (as the peer does on upload). */
static int do_upload(const char *root, const char *file, file_metadata_t *meta) {
  uint8_t wire[METADATA_PAYLOAD_MAX];
  node_id_t owner;
  ssize_t n;

  memset(owner.bytes, 0x33, sizeof owner.bytes);
  if (!upload_prepare(file, root, &owner, meta))
    return 0;
  n = metadata_pack(meta, wire, sizeof wire);
  if (n <= 0)
    return 0;
  return storage_put_meta(root, meta->filename, wire, (size_t)n);
}

static void cleanup(const char *root, const file_metadata_t *meta) {
  char path[STORAGE_PATH_MAX];
  char dir[STORAGE_PATH_MAX];
  uint32_t i;

  for (i = 0; i < meta->chunk_count; i++)
    if (storage_chunk_path(path, sizeof path, root, meta->object_id, i))
      unlink(path);
  if (storage_object_dir(dir, sizeof dir, root, meta->object_id))
    rmdir(dir);
  if (snprintf(path, sizeof path, "%s/index/%s.meta", root, meta->filename) > 0)
    unlink(path);
  if (snprintf(dir, sizeof dir, "%s/index", root) > 0)
    rmdir(dir);
  rmdir(root);
}

/* Round-trip: upload -> download reproduces the file byte for byte. */
static void round_trip(const char *label, const uint8_t *data, size_t len) {
  char root[] = "/tmp/bt_dl_XXXXXX";
  char file[] = "/tmp/bt_dlin_XXXXXX";
  char out[] = "/tmp/bt_dlout_XXXXXX";
  file_metadata_t meta;
  uint8_t *back = malloc(len ? len : 1);
  size_t back_len = 0;
  char msg[128];

  expect(mkdtemp(root) != NULL, "creates storage root");
  expect(make_temp_file(file, data, len) == 1, "creates input file");
  /* out must be a path; create it and reuse it. */
  { int fd = mkstemp(out); if (fd >= 0) close(fd); }

  expect(do_upload(root, file, &meta) == 1, "upload + index");

  snprintf(msg, sizeof msg, "download OK (%s)", label);
  expect(download_file(meta.filename, out, root) == 1, msg);

  expect(read_all(out, back, len ? len : 1, &back_len) == 1, "reads the output");
  snprintf(msg, sizeof msg, "byte-identical output (%s)", label);
  expect(back_len == len && (len == 0 || memcmp(back, data, len) == 0), msg);

  cleanup(root, &meta);
  metadata_release(&meta);
  unlink(file);
  unlink(out);
  free(back);
}

static void test_single_chunk(void) {
  const char *s = "small file for the CP2 download round-trip";
  round_trip("1 chunk", (const uint8_t *)s, strlen(s));
}

static void test_two_chunks(void) {
  size_t len = (size_t)CHUNK_SIZE + 123;
  uint8_t *data = malloc(len);
  size_t i;
  if (!data) {
    expect(0, "allocates 2-chunk data");
    return;
  }
  for (i = 0; i < len; i++)
    data[i] = (uint8_t)(i * 13 + 5);
  round_trip("2 chunks", data, len);
  free(data);
}

/* A corrupted chunk in storage is detected by SHA-256. */
static void test_corruption(void) {
  char root[] = "/tmp/bt_dlc_XXXXXX";
  char file[] = "/tmp/bt_dlcin_XXXXXX";
  const char *s = "content that will be corrupted in storage before download";
  size_t len = strlen(s);
  file_metadata_t meta;
  char cpath[STORAGE_PATH_MAX];
  FILE *fp;

  expect(mkdtemp(root) != NULL, "creates root (corruption)");
  expect(make_temp_file(file, (const uint8_t *)s, len) == 1, "creates file");
  expect(do_upload(root, file, &meta) == 1, "upload + index");

  /* Corrupts the stored chunk 0. */
  expect(storage_chunk_path(cpath, sizeof cpath, root, meta.object_id, 0) == 1,
         "path of chunk 0");
  fp = fopen(cpath, "r+b");
  expect(fp != NULL, "opens chunk 0");
  if (fp) {
    int c = fgetc(fp);
    fseek(fp, 0, SEEK_SET);
    fputc((c ^ 0xFF) & 0xFF, fp);
    fclose(fp);
  }

  expect(download_file(meta.filename, "/tmp/bt_dlc_out.bin", root) == 0,
         "download detects corruption and fails");
  unlink("/tmp/bt_dlc_out.bin");

  cleanup(root, &meta);
  metadata_release(&meta);
  unlink(file);
}

static void test_missing(void) {
  char root[] = "/tmp/bt_dlm_XXXXXX";
  expect(mkdtemp(root) != NULL, "creates root (missing)");
  expect(download_file("nonexistent.bin", "/tmp/bt_dlm_out.bin", root) == 0,
         "download of nonexistent name fails");
  rmdir(root);
}

static chord_peer_t ring_node(uint16_t port) {
  chord_peer_t p;

  memset(&p, 0, sizeof p);
  inet_pton(AF_INET, "127.0.0.1", &p.ipv4);
  p.port = port;
  return p;
}

/**
 * @brief Replica list (CP5): owner, successors without repetition, ceiling and entry at the end.
 */
static void test_replica_merge(void) {
  replica_endpoint_t out[REPLICATION_FACTOR + 1];
  chord_peer_t owner = ring_node(5102);
  chord_peer_t succ[3];
  size_t n;

  succ[0] = ring_node(5103);
  succ[1] = ring_node(5101);
  succ[2] = ring_node(5104);
  n = replica_merge(&owner, succ, 3, REPLICATION_FACTOR, NULL, 0, out, REPLICATION_FACTOR + 1);
  expect(n == 3, "owner + 2 successors, at the ceiling of 3");
  expect(out[0].port == 5102 && out[1].port == 5103 && out[2].port == 5101,
         "order: owner, then successors");
  expect(strcmp(out[0].host, "127.0.0.1") == 0, "address as text");

  succ[0] = ring_node(5102);
  succ[1] = ring_node(5102);
  n = replica_merge(&owner, succ, 2, REPLICATION_FACTOR, NULL, 0, out, REPLICATION_FACTOR + 1);
  expect(n == 1, "single-node ring: the owner appears once");

  succ[0] = ring_node(5103);
  n = replica_merge(&owner, succ, 1, REPLICATION_FACTOR, "127.0.0.1", 5101, out,
                    REPLICATION_FACTOR + 1);
  expect(n == 3 && out[2].port == 5101, "entry goes last when it is not a replica");
  n = replica_merge(&owner, succ, 1, REPLICATION_FACTOR, "127.0.0.1", 5103, out,
                    REPLICATION_FACTOR + 1);
  expect(n == 2, "entry that is already a replica is not repeated");

  n = replica_merge(NULL, NULL, 0, REPLICATION_FACTOR, "127.0.0.1", 55101, out,
                    REPLICATION_FACTOR + 1);
  expect(n == 1 && out[0].port == 55101, "no ring: only the entry");
}

int main(void) {
  test_single_chunk();
  test_two_chunks();
  test_corruption();
  test_missing();
  test_replica_merge();
  return test_report();
}
