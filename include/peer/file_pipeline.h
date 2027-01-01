#ifndef FILE_PIPELINE_H
#define FILE_PIPELINE_H

#include "../common/node.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @file file_pipeline.h
 * @brief CP2 file fragmentation: ObjectID and chunk hashes.
 *
 * First stage of the upload pipeline (`file → SHA-256 → fragmentation`).
 * Computes `ObjectID = SHA-256(file)` and, for each fixed-size chunk, the
 * SHA-256 of the **original** bytes (before any compression — contract C2).
 * LZ4 compression, storage, and transfer are later stages.
 */

/** Chunk size fixed by the specification: 4 MB (contract C4). */
#define CHUNK_SIZE (4u * 1024u * 1024u)

/**
 * @brief Result of fragmenting a file/buffer.
 *
 * @c chunk_hashes is a contiguous block of @c chunk_count × @c NODE_ID_SIZE bytes
 * (the SHA-256 of each chunk, in order), allocated by @c fragment_buffer /
 * @c file_fragment and released by @c file_fragmentation_release.
 */
typedef struct {
  uint8_t object_id[NODE_ID_SIZE]; /**< SHA-256 of the whole file. */
  uint64_t size;                   /**< Original size in bytes. */
  uint32_t chunk_count;            /**< ceil(size / CHUNK_SIZE); 0 if empty. */
  uint8_t *chunk_hashes;           /**< Contiguous hashes, or NULL if chunk_count is 0. */
} file_fragmentation_t;

/**
 * @brief Number of chunks for a file of @p size bytes.
 * @param size File size in bytes.
 * @return ceil(size / CHUNK_SIZE); 0 if @p size is 0.
 */
uint32_t file_chunk_count(uint64_t size);

/**
 * @brief Fragments an in-memory buffer: ObjectID and hash of each chunk.
 * @param data File bytes (may be NULL only if @p len is 0).
 * @param len Size of @p data in bytes.
 * @param out Receives the result; the caller releases it with @c file_fragmentation_release.
 * @return 1 on success, 0 on invalid argument or allocation/hash failure.
 */
int fragment_buffer(const uint8_t *data, size_t len, file_fragmentation_t *out);

/**
 * @brief Reads a file from disk and fragments it (see @c fragment_buffer).
 * @param path File path.
 * @param out Receives the result; the caller releases it with @c file_fragmentation_release.
 * @return 1 on success, 0 if the file cannot be opened/read or on fragmentation failure.
 */
int file_fragment(const char *path, file_fragmentation_t *out);

/**
 * @brief Releases the hash tail and zeroes the result.
 * @param out Result filled by @c fragment_buffer / @c file_fragment.
 */
void file_fragmentation_release(file_fragmentation_t *out);

#endif
