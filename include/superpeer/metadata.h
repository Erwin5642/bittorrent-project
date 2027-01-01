#ifndef METADATA_H
#define METADATA_H

#include "common/protocol.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @file metadata.h
 * @brief Super Peer metadata hash table, indexed by ObjectID.
 *
 * The record and the wire layout live in @c protocol.h. This module only
 * stores the records.
 */

/** Maximum number of records in the table. */
#define METADATA_TABLE_MAX 256

/**
 * @brief Hash table slot. The list of each bucket is chained through @c next.
 */
typedef struct {
  file_metadata_t meta; /**< Copy of the record. The table owns @c chunk_hashes. */
  int in_use;           /**< 1 if the slot holds a record. */
  int next;             /**< Next slot in the list, or -1. */
} metadata_slot_t;

/**
 * @brief In-memory hash table, chained by the ObjectID key.
 *
 * Fixed capacity. Lookup by name walks the slots in use. The caller
 * serializes access; the table has no lock of its own.
 */
typedef struct {
  metadata_slot_t slots[METADATA_TABLE_MAX]; /**< Record pool. */
  int buckets[METADATA_TABLE_MAX];           /**< Head of each list, or -1. */
  size_t count;                              /**< Records in use. */
} metadata_table_t;

/**
 * @brief Zeroes the table. Does not release hashes; the table must be empty.
 * @param table Destination; the caller allocates.
 */
void metadata_table_init(metadata_table_t *table);

/**
 * @brief Releases the hashes of each slot and leaves the table empty.
 * @param table Table to empty.
 */
void metadata_table_clear(metadata_table_t *table);

/**
 * @brief Inserts or updates a record by the ObjectID key.
 *
 * Copies the name, the identifiers, and the hash block. On the first
 * insertion, @c version stays as in the record. If the ObjectID already exists,
 * the fields are replaced and @c version becomes the stored value plus one.
 * @param table Destination table.
 * @param meta Record to copy. @c filename is a non-empty string.
 *             @c chunk_hashes is required when @c chunk_count is greater than zero.
 * @return 1 on success, 0 if invalid argument, zeroed ObjectID, empty name,
 *         or full table on a new insertion.
 * @note A full table does not write outside the pool and does not change the existing record.
 */
int metadata_table_put(metadata_table_t *table, const file_metadata_t *meta);

/**
 * @brief Looks up a record by ObjectID.
 * @param table Table to query.
 * @param object_id 32-byte key.
 * @return Pointer to the internal record, or NULL if absent.
 * @note The pointer is valid until the next @c metadata_table_put, @c metadata_table_install,
 *       @c metadata_table_delete, or @c metadata_table_clear.
 */
const file_metadata_t *metadata_table_find_id(const metadata_table_t *table,
                                              const uint8_t object_id[METADATA_OBJECT_ID_SIZE]);

/**
 * @brief Returns the index of the slot with this ObjectID.
 *
 * The lookup lands in the hash bucket and walks only that bucket's list.
 * @param table Table to query.
 * @param object_id 32-byte key.
 * @return Index in @c table->slots, or -1 if the key is absent or if an
 *         argument is null.
 * @note The index is valid until the next @c metadata_table_put, @c metadata_table_install,
 *       @c metadata_table_delete, or @c metadata_table_clear.
 */
int metadata_table_find_slot(const metadata_table_t *table,
                             const uint8_t object_id[METADATA_OBJECT_ID_SIZE]);

/**
 * @brief Looks up a record by logical name.
 * @param table Table to query.
 * @param filename NUL-terminated name. The comparison is exact.
 * @return Pointer to the first record with this name, or NULL.
 * @note The pointer is valid until the next @c metadata_table_put, @c metadata_table_install,
 *       @c metadata_table_delete, or @c metadata_table_clear.
 */
const file_metadata_t *metadata_table_find_name(const metadata_table_t *table, const char *filename);

/**
 * @brief Removes the record with this ObjectID.
 *
 * The slot leaves the hash bucket list and the hash block is released.
 * An absent key does not change the table.
 * @param table Destination table.
 * @param object_id 32-byte key.
 * @return 1 if a record was removed, 0 if the key was absent or if an
 *         argument is null.
 */
int metadata_table_delete(metadata_table_t *table, const uint8_t object_id[METADATA_OBJECT_ID_SIZE]);

/**
 * @brief Copies a record with the @c version that came in the input.
 *
 * Same fields as @c metadata_table_put. The record's @c version is stored
 * as is, on insertion and on replacement. Replaying the same entry does not
 * add again.
 * @param table Destination table.
 * @param meta Record to copy. @c filename is a non-empty string.
 *             @c chunk_hashes is required when @c chunk_count is greater than zero.
 * @return 1 on success, 0 if invalid argument, zeroed ObjectID, empty name,
 *         or full table on a new insertion.
 * @note A full table does not write outside the pool and does not change the existing record.
 */
int metadata_table_install(metadata_table_t *table, const file_metadata_t *meta);

#endif
