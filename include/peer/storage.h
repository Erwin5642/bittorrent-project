#ifndef STORAGE_H
#define STORAGE_H

#include "../common/node.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @file storage.h
 * @brief Local chunk storage by ObjectID (CP2).
 *
 * Each object becomes a directory `<root>/<objectid_hex>/` with one file per
 * chunk (`chunk_<i>.bin`). The layer is agnostic to chunk content: it stores and
 * returns raw bytes, whether compressed (LZ4) or not — compression is a
 * separate pipeline stage.
 */

/** Maximum length of a path built by this module, including the NUL. */
#define STORAGE_PATH_MAX 512

/**
 * @brief Builds the directory path of an object: `<root>/<objectid_hex>`.
 * @param out Destination buffer; the caller allocates.
 * @param out_cap Capacity of @p out in bytes.
 * @param root Root directory of the storage.
 * @param object_id 32-byte ObjectID.
 * @return 1 on success, 0 on invalid argument or truncation.
 */
int storage_object_dir(char *out, size_t out_cap, const char *root,
                       const uint8_t object_id[NODE_ID_SIZE]);

/**
 * @brief Builds the path of a chunk: `<root>/<objectid_hex>/chunk_<index>.bin`.
 * @param out Destination buffer; the caller allocates.
 * @param out_cap Capacity of @p out in bytes.
 * @param root Root directory of the storage.
 * @param object_id 32-byte ObjectID.
 * @param index Chunk index.
 * @return 1 on success, 0 on invalid argument or truncation.
 */
int storage_chunk_path(char *out, size_t out_cap, const char *root,
                       const uint8_t object_id[NODE_ID_SIZE], uint32_t index);

/**
 * @brief Writes a chunk to storage, creating the necessary directories.
 * @param root Root directory of the storage.
 * @param object_id 32-byte ObjectID.
 * @param index Chunk index.
 * @param data Chunk bytes.
 * @param len Size of @p data in bytes.
 * @return 1 on success, 0 on I/O error or invalid argument.
 */
int storage_put_chunk(const char *root, const uint8_t object_id[NODE_ID_SIZE],
                      uint32_t index, const uint8_t *data, size_t len);

/**
 * @brief Reads a chunk from storage.
 * @param root Root directory of the storage.
 * @param object_id 32-byte ObjectID.
 * @param index Chunk index.
 * @param out Destination; the caller allocates.
 * @param out_cap Capacity of @p out in bytes.
 * @param out_len Receives the number of bytes read.
 * @return 1 on success, 0 if it does not exist, does not fit in @p out, or on I/O error.
 */
int storage_get_chunk(const char *root, const uint8_t object_id[NODE_ID_SIZE],
                      uint32_t index, uint8_t *out, size_t out_cap, size_t *out_len);

/**
 * @brief Tells whether a chunk exists in storage.
 * @return 1 if it exists, 0 otherwise.
 */
int storage_has_chunk(const char *root, const uint8_t object_id[NODE_ID_SIZE],
                      uint32_t index);

/**
 * @brief Size in bytes of a stored chunk.
 * @return Chunk size, or -1 if it does not exist/on error.
 */
long storage_chunk_size(const char *root, const uint8_t object_id[NODE_ID_SIZE],
                        uint32_t index);

/**
 * @brief Writes the packed metadata indexed by name: `<root>/index/<name>.meta`.
 *
 * Lets `download` resolve `name → metadata` locally (the same as `LOOKUP`
 * would do over the network), since upload and download run on the same machine.
 * @param root Root directory of the storage.
 * @param name Logical name of the file; must not contain '/'.
 * @param data Metadata bytes (output of @c metadata_pack).
 * @param len Size of @p data.
 * @return 1 on success, 0 on invalid name or I/O error.
 */
int storage_put_meta(const char *root, const char *name, const uint8_t *data, size_t len);

/**
 * @brief Reads the packed metadata indexed by name (see @c storage_put_meta).
 * @param root Root directory of the storage.
 * @param name Logical name of the file.
 * @param out Destination; the caller allocates.
 * @param out_cap Capacity of @p out.
 * @param out_len Receives the number of bytes read.
 * @return 1 on success, 0 if it does not exist, does not fit, or on I/O error.
 */
int storage_get_meta(const char *root, const char *name, uint8_t *out, size_t out_cap,
                     size_t *out_len);

#endif
