/*
 * compression.c — LZ4 compression wrapper (single block).
 * Isolates the liblz4 dependency from the rest of the code, as node.c does
 * with OpenSSL. The LZ4 block format does not store the original size; the
 * decompressor takes the output capacity from the caller.
 */
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include <lz4.h>

#include "../../include/common/compression.h"

/* The LZ4 API uses int for sizes; rejects inputs that do not fit. */
size_t lz4_compress_bound(size_t in_len) {
	if (in_len == 0 || in_len > (size_t)LZ4_MAX_INPUT_SIZE)
		return 0;
	return (size_t)LZ4_compressBound((int)in_len);
}

int lz4_compress(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap,
                 size_t *out_len) {
	int written;

	if (!in || !out || !out_len || in_len == 0)
		return COMP_ERROR;
	if (in_len > (size_t)LZ4_MAX_INPUT_SIZE || out_cap > (size_t)INT_MAX)
		return COMP_ERROR;

	written = LZ4_compress_default((const char *)in, (char *)out, (int)in_len,
	                               (int)out_cap);
	if (written <= 0) /* 0 = did not fit in out_cap */
		return COMP_ERROR;

	*out_len = (size_t)written;
	return COMP_OK;
}

int lz4_decompress(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap,
                   size_t *out_len) {
	int produced;

	if (!in || !out || !out_len || in_len == 0)
		return COMP_ERROR;
	if (in_len > (size_t)INT_MAX || out_cap > (size_t)INT_MAX)
		return COMP_ERROR;

	produced = LZ4_decompress_safe((const char *)in, (char *)out, (int)in_len,
	                               (int)out_cap);
	if (produced < 0) /* corrupted data or out_cap too small */
		return COMP_ERROR;

	*out_len = (size_t)produced;
	return COMP_OK;
}
