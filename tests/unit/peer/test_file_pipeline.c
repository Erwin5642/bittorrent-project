#include "common/node.h"
#include "peer/file_pipeline.h"
#include "utils/test_utils.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/**
 * @file test_file_pipeline.c
 * @brief Fragmentation tests: chunk_count, ObjectID and per-chunk hash.
 */

/* ceil(size / CHUNK_SIZE), with 0 for an empty file. */
static void test_chunk_count(void) {
  expect(file_chunk_count(0) == 0, "0 bytes -> 0 chunks");
  expect(file_chunk_count(1) == 1, "1 byte -> 1 chunk");
  expect(file_chunk_count(CHUNK_SIZE) == 1, "CHUNK_SIZE -> 1 chunk");
  expect(file_chunk_count(CHUNK_SIZE + 1) == 2, "CHUNK_SIZE+1 -> 2 chunks");
  expect(file_chunk_count((uint64_t)CHUNK_SIZE * 3) == 3, "3*CHUNK_SIZE -> 3 chunks");
}

/* Buffer smaller than one chunk: 1 chunk, ObjectID and chunk hash match. */
static void test_single_chunk(void) {
  const char *msg = "small content to fragment into a single chunk";
  size_t len = strlen(msg);
  file_fragmentation_t frag;
  uint8_t ref[NODE_ID_SIZE];

  expect(fragment_buffer((const uint8_t *)msg, len, &frag) == 1,
         "fragment_buffer OK");
  expect(frag.size == len, "size == len");
  expect(frag.chunk_count == 1, "1 chunk");

  expect(sha256((const uint8_t *)msg, len, ref) == 1, "reference sha256");
  expect(memcmp(frag.object_id, ref, NODE_ID_SIZE) == 0,
         "ObjectID == sha256 of the file");
  expect(memcmp(frag.chunk_hashes, ref, NODE_ID_SIZE) == 0,
         "hash of the only chunk == sha256 of the file");

  file_fragmentation_release(&frag);
  expect(frag.chunk_hashes == NULL, "release clears chunk_hashes");
}

/* Two chunks (last one smaller): offsets and boundary hashes match. */
static void test_two_chunks(void) {
  size_t len = (size_t)CHUNK_SIZE + 7;
  uint8_t *buf = malloc(len);
  file_fragmentation_t frag;
  uint8_t ref0[NODE_ID_SIZE];
  uint8_t ref1[NODE_ID_SIZE];
  uint8_t refobj[NODE_ID_SIZE];
  size_t i;

  expect(buf != NULL, "allocates 2-chunk buffer");
  if (!buf)
    return;
  for (i = 0; i < len; i++)
    buf[i] = (uint8_t)(i * 31 + 7);

  expect(fragment_buffer(buf, len, &frag) == 1, "fragment_buffer 2 chunks OK");
  expect(frag.chunk_count == 2, "2 chunks");

  expect(sha256(buf, CHUNK_SIZE, ref0) == 1, "sha256 chunk 0");
  expect(sha256(buf + CHUNK_SIZE, 7, ref1) == 1, "sha256 chunk 1 (smaller)");
  expect(sha256(buf, len, refobj) == 1, "sha256 file");

  expect(memcmp(frag.chunk_hashes + 0 * NODE_ID_SIZE, ref0, NODE_ID_SIZE) == 0,
         "chunk 0 hash matches");
  expect(memcmp(frag.chunk_hashes + 1 * NODE_ID_SIZE, ref1, NODE_ID_SIZE) == 0,
         "chunk 1 (smaller) hash matches");
  expect(memcmp(frag.object_id, refobj, NODE_ID_SIZE) == 0, "ObjectID matches");

  file_fragmentation_release(&frag);
  free(buf);
}

/* Same content -> same ObjectID; modified content -> different ObjectID. */
static void test_object_id_stability(void) {
  const char *a = "identical document";
  const char *b = "identical documenX"; /* 1 byte different */
  file_fragmentation_t fa;
  file_fragmentation_t fb;
  file_fragmentation_t fa2;

  expect(fragment_buffer((const uint8_t *)a, strlen(a), &fa) == 1, "frag a");
  expect(fragment_buffer((const uint8_t *)a, strlen(a), &fa2) == 1, "frag a again");
  expect(fragment_buffer((const uint8_t *)b, strlen(b), &fb) == 1, "frag b");

  expect(memcmp(fa.object_id, fa2.object_id, NODE_ID_SIZE) == 0,
         "same content -> same ObjectID");
  expect(memcmp(fa.object_id, fb.object_id, NODE_ID_SIZE) != 0,
         "different content -> different ObjectID");

  file_fragmentation_release(&fa);
  file_fragmentation_release(&fa2);
  file_fragmentation_release(&fb);
}

/* file_fragment reads from disk and produces the same result as fragment_buffer. */
static void test_file_fragment(void) {
  char path[] = "/tmp/bt_frag_XXXXXX";
  const char *msg = "file on disk to fragment";
  size_t len = strlen(msg);
  int fd;
  file_fragmentation_t frag;
  uint8_t ref[NODE_ID_SIZE];

  fd = mkstemp(path);
  expect(fd >= 0, "creates temporary file");
  if (fd < 0)
    return;
  expect(write(fd, msg, len) == (ssize_t)len, "writes the file");
  close(fd);

  expect(file_fragment(path, &frag) == 1, "file_fragment OK");
  expect(frag.size == len, "file size");
  expect(frag.chunk_count == 1, "1 chunk");
  expect(sha256((const uint8_t *)msg, len, ref) == 1, "reference sha256");
  expect(memcmp(frag.object_id, ref, NODE_ID_SIZE) == 0, "file ObjectID");

  file_fragmentation_release(&frag);
  unlink(path);

  expect(file_fragment("/tmp/bt_frag_nonexistent_zzz", &frag) == 0,
         "file_fragment fails on nonexistent file");
}

/* Invalid arguments return 0 without crashing. */
static void test_error_paths(void) {
  file_fragmentation_t frag;
  uint8_t byte = 0x42;

  expect(fragment_buffer(&byte, 1, NULL) == 0, "NULL out -> 0");
  expect(fragment_buffer(NULL, 5, &frag) == 0, "NULL data with len>0 -> 0");
  expect(file_fragment(NULL, &frag) == 0, "NULL path -> 0");
}

int main(void) {
  test_chunk_count();
  test_single_chunk();
  test_two_chunks();
  test_object_id_stability();
  test_file_fragment();
  test_error_paths();
  return test_report();
}
