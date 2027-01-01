#include "superpeer/metadata.h"
#include "utils/test_utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @file test_metadata.c
 * @brief Tests for the metadata hash table, without sockets.
 */

static void fill_id(uint8_t id[METADATA_OBJECT_ID_SIZE], uint8_t seed) {
  size_t i;

  for (i = 0; i < METADATA_OBJECT_ID_SIZE; i++) {
    id[i] = (uint8_t)(seed + i);
  }
}

static file_metadata_t make_meta(uint8_t seed, const char *name, uint32_t version, uint32_t chunks) {
  file_metadata_t meta;
  size_t i;

  metadata_init(&meta);
  fill_id(meta.object_id, seed);
  strncpy(meta.filename, name, METADATA_FILENAME_MAX - 1);
  meta.size = 1000 + seed;
  meta.chunk_count = chunks;
  meta.version = version;
  fill_id(meta.owner.bytes, (uint8_t)(seed + 3));
  if (chunks > 0) {
    meta.chunk_hashes = malloc((size_t)chunks * METADATA_CHUNK_HASH_SIZE);
    for (i = 0; i < (size_t)chunks * METADATA_CHUNK_HASH_SIZE; i++) {
      meta.chunk_hashes[i] = (uint8_t)(seed + i);
    }
  }
  return meta;
}

static void test_put_find_and_hashes(void) {
  metadata_table_t *table = malloc(sizeof *table);
  file_metadata_t meta;
  const file_metadata_t *found;
  uint8_t id[METADATA_OBJECT_ID_SIZE];

  metadata_table_init(table);
  meta = make_meta(1, "file.pdf", 4, 2);
  expect(metadata_table_put(table, &meta) == 1, "inserts record");
  expect(table->count == 1, "count 1");
  fill_id(id, 1);
  found = metadata_table_find_id(table, id);
  expect(found != NULL && found->version == 4, "first version remains");
  expect(found != NULL && found->size == meta.size, "size copied");
  expect(found != NULL && found->chunk_hashes != meta.chunk_hashes, "hashes are a copy");
  expect(found != NULL && memcmp(found->chunk_hashes, meta.chunk_hashes, 2 * METADATA_CHUNK_HASH_SIZE) == 0,
         "hash bytes match");
  found = metadata_table_find_name(table, "file.pdf");
  expect(found != NULL && memcmp(found->object_id, id, METADATA_OBJECT_ID_SIZE) == 0, "lookup by name");

  metadata_release(&meta);
  metadata_table_clear(table);
  expect(table->count == 0, "clear empties");
  expect(metadata_table_find_name(table, "file.pdf") == NULL, "name gone after clear");
  free(table);
}

static void test_update_increments_version(void) {
  metadata_table_t *table = malloc(sizeof *table);
  file_metadata_t first;
  file_metadata_t second;
  const file_metadata_t *found;
  uint8_t id[METADATA_OBJECT_ID_SIZE];

  metadata_table_init(table);
  first = make_meta(8, "a.pdf", 1, 1);
  second = make_meta(8, "b.pdf", 99, 1);
  second.chunk_hashes[0] = 0xAB;
  expect(metadata_table_put(table, &first) == 1, "first put");
  expect(metadata_table_put(table, &second) == 1, "put of the same key");
  expect(table->count == 1, "update does not duplicate");
  fill_id(id, 8);
  found = metadata_table_find_id(table, id);
  expect(found != NULL && found->version == 2, "stored version plus one");
  expect(found != NULL && strcmp(found->filename, "b.pdf") == 0, "name replaced");
  expect(found != NULL && found->chunk_hashes[0] == 0xAB, "new hash");
  found = metadata_table_find_name(table, "a.pdf");
  expect(found == NULL, "old name removed");

  metadata_release(&first);
  metadata_release(&second);
  metadata_table_clear(table);
  free(table);
}

static void test_reject_invalid_and_full(void) {
  metadata_table_t *table = malloc(sizeof *table);
  file_metadata_t meta;
  file_metadata_t extra;
  uint8_t id[METADATA_OBJECT_ID_SIZE];
  size_t i;

  metadata_table_init(table);
  meta = make_meta(1, "ok.pdf", 0, 0);
  expect(metadata_table_put(NULL, &meta) == 0, "NULL table");
  expect(metadata_table_put(table, NULL) == 0, "NULL record");
  memset(meta.object_id, 0, METADATA_OBJECT_ID_SIZE);
  expect(metadata_table_put(table, &meta) == 0, "zeroed ObjectID");
  fill_id(meta.object_id, 1);
  meta.filename[0] = '\0';
  expect(metadata_table_put(table, &meta) == 0, "empty name");
  expect(table->count == 0, "rejection does not insert");

  for (i = 0; i < METADATA_TABLE_MAX; i++) {
    file_metadata_t item = make_meta((uint8_t)i, "n.pdf", 0, 0);
    item.object_id[0] = (uint8_t)i;
    item.object_id[1] = (uint8_t)(i >> 8);
    if (i == 0) {
      item.object_id[2] = 1;
    }
    snprintf(item.filename, METADATA_FILENAME_MAX, "f%zu.pdf", i);
    if (!metadata_table_put(table, &item)) {
      expect(0, "fills the table");
      metadata_release(&item);
      break;
    }
    metadata_release(&item);
  }
  expect(table->count == METADATA_TABLE_MAX, "table at the limit");

  extra = make_meta(9, "extra.pdf", 0, 0);
  extra.object_id[0] = 0xFF;
  extra.object_id[1] = 0xFF;
  extra.object_id[2] = 0xFF;
  expect(metadata_table_put(table, &extra) == 0, "new insert into full table fails");
  expect(table->count == METADATA_TABLE_MAX, "count does not grow");

  fill_id(id, 0);
  id[0] = 0;
  id[1] = 0;
  id[2] = 1;
  meta = make_meta(0, "updated.pdf", 7, 0);
  memcpy(meta.object_id, id, METADATA_OBJECT_ID_SIZE);
  expect(metadata_table_put(table, &meta) == 1, "update on full table succeeds");
  expect(metadata_table_find_id(table, id)->version == 1, "version incremented at the limit");

  metadata_release(&meta);
  metadata_release(&extra);
  metadata_table_clear(table);
  free(table);
}

static int bucket_of_slot(const metadata_table_t *table, int slot) {
  size_t b;

  for (b = 0; b < METADATA_TABLE_MAX; b++) {
    int idx = table->buckets[b];

    while (idx != -1) {
      if (idx == slot) {
        return (int)b;
      }
      idx = table->slots[idx].next;
    }
  }
  return -1;
}

static void test_delete_unlinks_bucket_chain(void) {
  metadata_table_t *table = malloc(sizeof *table);
  file_metadata_t head;
  file_metadata_t mid;
  file_metadata_t tail;
  int slot_head;
  int slot_mid;
  int slot_tail;
  int bucket;
  uint8_t missing[METADATA_OBJECT_ID_SIZE];

  metadata_table_init(table);
  /* Seeds 0, 1 and 3 fall into the same FNV-1a bucket. A new insert goes at the head. */
  tail = make_meta(0, "tail.pdf", 1, 0);
  mid = make_meta(1, "mid.pdf", 1, 2);
  head = make_meta(3, "head.pdf", 1, 0);
  expect(metadata_table_put(table, &tail) == 1, "inserts tail");
  expect(metadata_table_put(table, &mid) == 1, "inserts middle");
  expect(metadata_table_put(table, &head) == 1, "inserts head");

  slot_tail = metadata_table_find_slot(table, tail.object_id);
  slot_mid = metadata_table_find_slot(table, mid.object_id);
  slot_head = metadata_table_find_slot(table, head.object_id);
  expect(slot_tail >= 0 && slot_mid >= 0 && slot_head >= 0, "indices of the three");
  expect(slot_tail != slot_mid && slot_mid != slot_head, "distinct indices");
  expect(memcmp(table->slots[slot_mid].meta.object_id, mid.object_id, METADATA_OBJECT_ID_SIZE) == 0,
         "index points to the middle");
  bucket = bucket_of_slot(table, slot_head);
  expect(bucket >= 0 && bucket_of_slot(table, slot_mid) == bucket && bucket_of_slot(table, slot_tail) == bucket,
         "all three share the bucket");
  expect(table->buckets[bucket] == slot_head, "last inserted is the head");

  expect(metadata_table_delete(NULL, mid.object_id) == 0, "delete with NULL table");
  expect(metadata_table_delete(table, NULL) == 0, "delete with NULL key");
  expect(metadata_table_find_slot(NULL, mid.object_id) == -1, "lookup without table");
  memset(missing, 0x5A, sizeof missing);
  expect(metadata_table_delete(table, missing) == 0, "missing key");
  expect(table->count == 3, "missing key leaves count alone");

  expect(metadata_table_delete(table, mid.object_id) == 1, "removes the middle of the list");
  expect(table->count == 2, "count after the middle");
  expect(table->slots[slot_mid].in_use == 0, "middle slot free");
  expect(metadata_table_find_slot(table, mid.object_id) == -1, "middle not found");
  expect(metadata_table_find_id(table, head.object_id) != NULL, "head remains");
  expect(metadata_table_find_id(table, tail.object_id) != NULL, "tail remains");
  expect(table->slots[slot_head].next == slot_tail, "head now points to the tail");
  expect(bucket_of_slot(table, slot_mid) < 0, "middle left the bucket");

  expect(metadata_table_delete(table, head.object_id) == 1, "removes the head");
  expect(table->buckets[bucket] == slot_tail, "tail becomes the head");
  expect(metadata_table_find_id(table, tail.object_id) != NULL, "tail still there");
  expect(metadata_table_delete(table, tail.object_id) == 1, "removes the tail");
  expect(table->count == 0, "table empty");
  expect(table->buckets[bucket] == -1, "bucket head empty");
  expect(metadata_table_delete(table, tail.object_id) == 0, "second removal");

  metadata_release(&head);
  metadata_release(&mid);
  metadata_release(&tail);
  metadata_table_clear(table);
  free(table);
}

static void test_two_names_same_label(void) {
  metadata_table_t *table = malloc(sizeof *table);
  file_metadata_t a;
  file_metadata_t b;
  const file_metadata_t *found;

  metadata_table_init(table);
  a = make_meta(1, "same.pdf", 0, 0);
  b = make_meta(2, "same.pdf", 0, 0);
  expect(metadata_table_put(table, &a) == 1, "first name");
  expect(metadata_table_put(table, &b) == 1, "second equal name");
  found = metadata_table_find_name(table, "same.pdf");
  expect(found != NULL && memcmp(found->object_id, a.object_id, METADATA_OBJECT_ID_SIZE) == 0,
         "the first slot with the name wins");

  metadata_release(&a);
  metadata_release(&b);
  metadata_table_clear(table);
  free(table);
}

int main(void) {
  test_put_find_and_hashes();
  test_update_increments_version();
  test_reject_invalid_and_full();
  test_delete_unlinks_bucket_chain();
  test_two_names_same_label();
  return test_report();
}
