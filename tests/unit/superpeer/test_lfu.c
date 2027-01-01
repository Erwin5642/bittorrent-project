#include "superpeer/lfu.h"
#include "utils/test_utils.h"

#include <stdio.h>
#include <string.h>

/**
 * @file test_lfu.c
 * @brief Tests for one LFU cache region, without sockets.
 */

static void fill_id(uint8_t id[METADATA_OBJECT_ID_SIZE], uint8_t seed) {
  memset(id, seed, METADATA_OBJECT_ID_SIZE);
}

/* Inserts `key` with the value equal to the key itself. */
static int put_key(lfu_cache_t *c, const char *key, uint8_t seed, int *evicted) {
  uint8_t id[METADATA_OBJECT_ID_SIZE];

  fill_id(id, seed);
  return lfu_put(c, key, id, (const uint8_t *)key, strlen(key) + 1, evicted);
}

static int get_key(lfu_cache_t *c, const char *key, uint64_t *freq) {
  uint8_t out[LFU_KEY_MAX];
  size_t len = 0;

  return lfu_get(c, key, out, sizeof out, &len, freq);
}

/**
 * @brief Miss, insert and hit on the same key; the hit returns the inserted value.
 */
static void test_miss_then_hit(void) {
  lfu_cache_t c;
  uint8_t out[LFU_KEY_MAX];
  size_t len = 0;
  uint64_t freq = 0;
  uint64_t hits = 0;
  uint64_t misses = 0;
  int evicted = 1;

  expect(lfu_init(&c, 4) == 1, "4-slot region starts");
  expect(lfu_get(&c, "a.pdf", out, sizeof out, &len, &freq) == 0, "first access is a miss");
  expect(put_key(&c, "a.pdf", 1, &evicted) == 1 && evicted == 0, "inserts without evicting");
  expect(lfu_get(&c, "a.pdf", out, sizeof out, &len, &freq) == 1, "second access is a hit");
  expect(freq == 2, "hit sets frequency to 2");
  expect(len == strlen("a.pdf") + 1 && strcmp((const char *)out, "a.pdf") == 0,
         "hit returns the inserted value");
  lfu_stats(&c, &hits, &misses, NULL);
  expect(hits == 1 && misses == 1, "counters: 1 hit, 1 miss");
  lfu_destroy(&c);
}

/**
 * @brief When full, the lowest-frequency entry is evicted.
 */
static void test_evicts_lowest_frequency(void) {
  lfu_cache_t c;
  uint64_t freq = 0;
  uint64_t evictions = 0;
  int evicted = 0;

  expect(lfu_init(&c, 2) == 1, "2-slot region starts");
  put_key(&c, "hot", 1, NULL);
  put_key(&c, "cold", 2, NULL);
  get_key(&c, "hot", &freq);
  get_key(&c, "hot", &freq);
  expect(put_key(&c, "new", 3, &evicted) == 1 && evicted == 1, "third key evicts");
  expect(get_key(&c, "cold", NULL) == 0, "lowest-frequency entry is evicted");
  expect(get_key(&c, "hot", NULL) == 1, "most accessed stays");
  expect(get_key(&c, "new", NULL) == 1, "the new one was inserted");
  lfu_stats(&c, NULL, NULL, &evictions);
  expect(evictions == 1, "one eviction counted");
  lfu_destroy(&c);
}

/**
 * @brief Frequency tie: the least recently accessed entry is evicted.
 */
static void test_tie_evicts_oldest(void) {
  lfu_cache_t c;
  int evicted = 0;

  expect(lfu_init(&c, 2) == 1, "2-slot region starts");
  put_key(&c, "older", 1, NULL);
  put_key(&c, "newer", 2, NULL);
  expect(put_key(&c, "new", 3, &evicted) == 1 && evicted == 1, "evicts on tie");
  expect(get_key(&c, "older", NULL) == 0, "on a tie the least recently accessed is evicted");
  expect(get_key(&c, "newer", NULL) == 1, "the most recent stays");
  lfu_destroy(&c);
}

/**
 * @brief Invalidating an ObjectID removes the key; the next access is a miss.
 */
static void test_invalidate_object(void) {
  lfu_cache_t c;
  uint8_t id[METADATA_OBJECT_ID_SIZE];
  uint8_t other[METADATA_OBJECT_ID_SIZE];

  expect(lfu_init(&c, 4) == 1, "4-slot region starts");
  put_key(&c, "a.pdf", 1, NULL);
  put_key(&c, "b.pdf", 2, NULL);
  fill_id(id, 1);
  fill_id(other, 9);
  expect(lfu_invalidate_object(&c, other) == 0, "missing ObjectID removes nothing");
  expect(lfu_invalidate_object(&c, id) == 1, "removes the ObjectID entry");
  expect(get_key(&c, "a.pdf", NULL) == 0, "miss after invalidation");
  expect(get_key(&c, "b.pdf", NULL) == 1, "other ObjectID remains");
  lfu_destroy(&c);
}

/**
 * @brief Reinserting the same key replaces the value and keeps the frequency.
 */
static void test_reput_keeps_frequency(void) {
  lfu_cache_t c;
  uint8_t id[METADATA_OBJECT_ID_SIZE];
  uint8_t out[16];
  size_t len = 0;
  uint64_t freq = 0;
  int evicted = 1;

  expect(lfu_init(&c, 1) == 1, "1-slot region starts");
  fill_id(id, 1);
  lfu_put(&c, "k", id, (const uint8_t *)"v1", 3, NULL);
  lfu_get(&c, "k", out, sizeof out, &len, &freq);
  expect(lfu_put(&c, "k", id, (const uint8_t *)"v2", 3, &evicted) == 1 && evicted == 0,
         "same key does not evict");
  expect(lfu_get(&c, "k", out, sizeof out, &len, &freq) == 1 && freq == 3,
         "frequency keeps counting");
  expect(strcmp((const char *)out, "v2") == 0, "value was replaced");
  lfu_destroy(&c);
}

/**
 * @brief Invalid arguments and short destination.
 */
static void test_rejects(void) {
  lfu_cache_t c;
  uint8_t id[METADATA_OBJECT_ID_SIZE];
  uint8_t tiny[2];
  size_t len = 0;
  uint64_t hits = 0;
  uint64_t misses = 0;

  expect(lfu_init(&c, 0) == 0, "capacity 0 fails");
  expect(lfu_init(NULL, 4) == 0, "null region fails");
  expect(lfu_init(&c, 2) == 1, "2-slot region starts");
  fill_id(id, 1);
  expect(lfu_put(&c, "k", id, (const uint8_t *)"x", 0, NULL) == 0, "empty value fails");
  expect(lfu_put(&c, "k", id, (const uint8_t *)"valor", 6, NULL) == 1, "inserts");
  expect(lfu_get(&c, "k", tiny, sizeof tiny, &len, NULL) == -1, "short destination fails");
  lfu_stats(&c, &hits, &misses, NULL);
  expect(hits == 0 && misses == 0, "short destination is not counted");
  lfu_destroy(&c);
  lfu_destroy(NULL);
}

int main(void) {
  test_miss_then_hit();
  test_evicts_lowest_frequency();
  test_tie_evicts_oldest();
  test_invalidate_object();
  test_reput_keeps_frequency();
  test_rejects();
  return test_report();
}
