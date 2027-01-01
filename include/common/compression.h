#ifndef COMPRESSION_H
#define COMPRESSION_H

#include <stddef.h>
#include <stdint.h>

/**
 * @file compression.h
 * @brief LZ4 compression wrapper (single block), isolating the library dependency.
 *
 * Used in the CP2 file pipeline: each chunk is compressed before
 * transfer/storage and decompressed on receipt. The LZ4 block format does not
 * store the original size; the caller decompressing must know it (on download
 * it comes from the metadata) and pass it as the output capacity.
 */

/** Operation completed successfully. */
#define COMP_OK 0
/** Invalid argument, insufficient output buffer, or library failure. */
#define COMP_ERROR -1

/**
 * @brief Upper bound of the compressed size for an input of @p in_len bytes.
 *
 * Useful for sizing the output buffer of @c lz4_compress.
 * @param in_len Input size in bytes.
 * @return Minimum safe capacity for the output, or 0 if @p in_len is invalid
 *         (0 or larger than the library supports).
 */
size_t lz4_compress_bound(size_t in_len);

/**
 * @brief Compresses a buffer with LZ4 (single block).
 * @param in Input bytes.
 * @param in_len Size of @p in in bytes (> 0).
 * @param out Destination; the caller allocates at least @c lz4_compress_bound(in_len) bytes.
 * @param out_cap Capacity of @p out in bytes.
 * @param out_len Receives the number of bytes written to @p out.
 * @return @c COMP_OK on success, @c COMP_ERROR on invalid argument, short
 *         buffer, or library failure.
 */
int lz4_compress(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap,
                 size_t *out_len);

/**
 * @brief Decompresses an LZ4 block produced by @c lz4_compress.
 * @param in Compressed bytes.
 * @param in_len Size of @p in in bytes (> 0).
 * @param out Destination; the caller allocates at least the original size.
 * @param out_cap Capacity of @p out in bytes (>= known original size).
 * @param out_len Receives the number of decompressed bytes.
 * @return @c COMP_OK on success, @c COMP_ERROR on invalid argument, short
 *         buffer, or corrupted data.
 */
int lz4_decompress(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap,
                   size_t *out_len);

#endif
