/*
 * file_pipeline.c — file chunking for CP2.
 * Computes the ObjectID (SHA-256 of the file) and the SHA-256 of each 4 MB chunk,
 * over the original bytes, before any compression (contract C2).
 * Reuses the sha256() wrapper from node.c; adds no crypto dependency.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../include/peer/file_pipeline.h"
#include "../../include/common/node.h"

uint32_t file_chunk_count(uint64_t size) {
	if (size == 0)
		return 0;
	return (uint32_t)((size + CHUNK_SIZE - 1) / CHUNK_SIZE);
}

int fragment_buffer(const uint8_t *data, size_t len, file_fragmentation_t *out) {
	uint32_t i;
	uint32_t count;

	if (!out)
		return 0;
	if (len > 0 && !data)
		return 0;

	memset(out, 0, sizeof *out);
	out->size = (uint64_t)len;

	/* ObjectID = SHA-256 of the whole file. */
	if (!sha256(data, len, out->object_id))
		return 0;

	count = file_chunk_count((uint64_t)len);
	out->chunk_count = count;
	if (count == 0)
		return 1; /* empty file: no hash tail */

	out->chunk_hashes = malloc((size_t)count * NODE_ID_SIZE);
	if (!out->chunk_hashes) {
		memset(out, 0, sizeof *out);
		return 0;
	}

	/* Hash of each chunk over the original bytes; the last one may be smaller. */
	for (i = 0; i < count; i++) {
		size_t off = (size_t)i * CHUNK_SIZE;
		size_t clen = len - off < CHUNK_SIZE ? len - off : CHUNK_SIZE;
		if (!sha256(data + off, clen, out->chunk_hashes + (size_t)i * NODE_ID_SIZE)) {
			file_fragmentation_release(out);
			return 0;
		}
	}

	return 1;
}

int file_fragment(const char *path, file_fragmentation_t *out) {
	FILE *fp;
	long size;
	uint8_t *buf = NULL;
	int rc = 0;

	if (!path || !out)
		return 0;

	fp = fopen(path, "rb");
	if (!fp)
		return 0;

	if (fseek(fp, 0, SEEK_END) != 0)
		goto done;
	size = ftell(fp);
	if (size < 0)
		goto done;
	if (fseek(fp, 0, SEEK_SET) != 0)
		goto done;

	if (size > 0) {
		buf = malloc((size_t)size);
		if (!buf)
			goto done;
		if (fread(buf, 1, (size_t)size, fp) != (size_t)size)
			goto done;
	}

	rc = fragment_buffer(buf, (size_t)size, out);

done:
	free(buf);
	fclose(fp);
	return rc;
}

void file_fragmentation_release(file_fragmentation_t *out) {
	if (!out)
		return;
	free(out->chunk_hashes);
	memset(out, 0, sizeof *out);
}
