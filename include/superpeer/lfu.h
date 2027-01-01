#ifndef LFU_H
#define LFU_H

#include "common/protocol.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @file lfu.h
 * @brief One region of the Super Peer LFU cache (CP5).
 *
 * Each access increments the entry frequency. When full, the region evicts the
 * lowest-frequency entry and, on a tie, the one with the oldest access. The
 * last access is a logical clock of the region, not the wall clock. Each region
 * has its own lock, which is a leaf: no function in the module takes another lock.
 */

/** Key size, including the NUL. The key is the record name. */
#define LFU_KEY_MAX METADATA_FILENAME_MAX

/**
 * @brief Entry of a region.
 */
typedef struct {
  char key[LFU_KEY_MAX];                       /**< Key, NUL-terminated. */
  uint8_t object_id[METADATA_OBJECT_ID_SIZE];  /**< ObjectID of the record, for invalidation. */
  uint8_t *value;                              /**< Stored bytes; the region owns them. */
  size_t value_len;                            /**< Size of @c value. */
  uint64_t frequency;                          /**< Accesses since insertion. */
  uint64_t last_access;                        /**< Logical clock of the last access. */
  int used;                                    /**< 1 if the slot is occupied. */
} lfu_entry_t;

/**
 * @brief Cache region, with its own capacity and counters.
 */
typedef struct {
  lfu_entry_t *entries;  /**< @c capacity slots. */
  size_t capacity;       /**< Maximum number of entries. */
  uint64_t clock;        /**< Logical clock; grows on every access or insertion. */
  uint64_t hits;         /**< @c lfu_get calls that found the key. */
  uint64_t misses;       /**< @c lfu_get calls that did not find it. */
  uint64_t evictions;    /**< Entries evicted for lack of space. */
  pthread_mutex_t lock;  /**< Serializes the region. */
} lfu_cache_t;

/**
 * @brief Creates an empty region.
 * @param cache Destination; the caller allocates.
 * @param capacity Maximum number of entries; 0 fails.
 * @return 1 on success, 0 if invalid argument, memory, or mutex fail.
 */
int lfu_init(lfu_cache_t *cache, size_t capacity);

/**
 * @brief Releases the values, the slots, and the lock.
 * @param cache Region created by @c lfu_init. Null is ignored.
 */
void lfu_destroy(lfu_cache_t *cache);

/**
 * @brief Looks up the key. On a hit, counts the access and copies the value.
 * @param cache Region.
 * @param key Key, NUL-terminated.
 * @param out Destination for the value; the caller allocates.
 * @param out_cap Capacity of @p out.
 * @param out_len Receives the size of the value on a hit.
 * @param frequency Receives the frequency after this access on a hit. May be null.
 * @return 1 on a hit, 0 on a miss, -1 if invalid argument or @p out_cap is
 *         smaller than the value. Only hits and misses go into the counters.
 */
int lfu_get(lfu_cache_t *cache, const char *key, uint8_t *out, size_t out_cap,
            size_t *out_len, uint64_t *frequency);

/**
 * @brief Inserts the key with frequency 1, evicting if the region is full.
 *
 * If the key already exists (two concurrent misses on the same key), replaces
 * the value and keeps the frequency.
 * @param cache Region.
 * @param key Key, NUL-terminated, shorter than @c LFU_KEY_MAX.
 * @param object_id ObjectID of the record.
 * @param value Bytes to store; the region copies them.
 * @param value_len Size of @p value; 0 fails.
 * @param evicted Receives 1 if an entry was evicted. May be null.
 * @return 1 on success, 0 if invalid argument or out of memory.
 */
int lfu_put(lfu_cache_t *cache, const char *key, const uint8_t object_id[METADATA_OBJECT_ID_SIZE],
            const uint8_t *value, size_t value_len, int *evicted);

/**
 * @brief Removes the entries of an ObjectID.
 * @param cache Region.
 * @param object_id ObjectID whose record changed.
 * @return Number of entries removed.
 */
size_t lfu_invalidate_object(lfu_cache_t *cache, const uint8_t object_id[METADATA_OBJECT_ID_SIZE]);

/**
 * @brief Reads the region counters.
 * @param cache Region.
 * @param hits Receives the hits. May be null.
 * @param misses Receives the misses. May be null.
 * @param evictions Receives the evictions. May be null.
 */
void lfu_stats(lfu_cache_t *cache, uint64_t *hits, uint64_t *misses, uint64_t *evictions);

#endif
