/*
 * storage.c — local chunk storage by ObjectID (CP2).
 * Layout: <root>/<objectid_hex>/chunk_<i>.bin. Stores raw bytes; this layer
 * neither knows nor needs to know whether the chunk is compressed.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "../../include/peer/storage.h"
#include "../../include/common/node.h"

/* Writes the ObjectID as 64 lowercase hex characters + NUL. */
static void hex_object_id(const uint8_t object_id[NODE_ID_SIZE], char out[NODE_ID_HEX_SIZE]) {
	static const char digits[] = "0123456789abcdef";
	size_t i;

	for (i = 0; i < NODE_ID_SIZE; i++) {
		out[i * 2] = digits[object_id[i] >> 4];
		out[i * 2 + 1] = digits[object_id[i] & 0x0F];
	}
	out[NODE_ID_SIZE * 2] = '\0';
}

/* tolerant mkdir: succeeds if it created the directory or it already existed. */
static int mkdir_ok(const char *path) {
	if (mkdir(path, 0777) == 0)
		return 1;
	return errno == EEXIST;
}

int storage_object_dir(char *out, size_t out_cap, const char *root,
                       const uint8_t object_id[NODE_ID_SIZE]) {
	char hex[NODE_ID_HEX_SIZE];
	int n;

	if (!out || !root || !object_id)
		return 0;

	hex_object_id(object_id, hex);
	n = snprintf(out, out_cap, "%s/%s", root, hex);
	if (n < 0 || (size_t)n >= out_cap)
		return 0;
	return 1;
}

int storage_chunk_path(char *out, size_t out_cap, const char *root,
                       const uint8_t object_id[NODE_ID_SIZE], uint32_t index) {
	char hex[NODE_ID_HEX_SIZE];
	int n;

	if (!out || !root || !object_id)
		return 0;

	hex_object_id(object_id, hex);
	n = snprintf(out, out_cap, "%s/%s/chunk_%u.bin", root, hex, index);
	if (n < 0 || (size_t)n >= out_cap)
		return 0;
	return 1;
}

int storage_put_chunk(const char *root, const uint8_t object_id[NODE_ID_SIZE],
                      uint32_t index, const uint8_t *data, size_t len) {
	char dir[STORAGE_PATH_MAX];
	char path[STORAGE_PATH_MAX];
	FILE *fp;

	if (!root || !object_id || (len > 0 && !data))
		return 0;
	if (!storage_object_dir(dir, sizeof dir, root, object_id))
		return 0;
	if (!storage_chunk_path(path, sizeof path, root, object_id, index))
		return 0;

	/* Creates the root and the object directory (one level each). */
	if (!mkdir_ok(root) || !mkdir_ok(dir))
		return 0;

	fp = fopen(path, "wb");
	if (!fp)
		return 0;
	if (len > 0 && fwrite(data, 1, len, fp) != len) {
		fclose(fp);
		return 0;
	}
	if (fclose(fp) != 0)
		return 0;
	return 1;
}

int storage_get_chunk(const char *root, const uint8_t object_id[NODE_ID_SIZE],
                      uint32_t index, uint8_t *out, size_t out_cap, size_t *out_len) {
	char path[STORAGE_PATH_MAX];
	FILE *fp;
	long size;
	int rc = 0;

	if (!root || !object_id || !out || !out_len)
		return 0;
	if (!storage_chunk_path(path, sizeof path, root, object_id, index))
		return 0;

	fp = fopen(path, "rb");
	if (!fp)
		return 0;

	if (fseek(fp, 0, SEEK_END) != 0)
		goto done;
	size = ftell(fp);
	if (size < 0 || (size_t)size > out_cap)
		goto done;
	if (fseek(fp, 0, SEEK_SET) != 0)
		goto done;
	if (size > 0 && fread(out, 1, (size_t)size, fp) != (size_t)size)
		goto done;

	*out_len = (size_t)size;
	rc = 1;

done:
	fclose(fp);
	return rc;
}

int storage_has_chunk(const char *root, const uint8_t object_id[NODE_ID_SIZE],
                      uint32_t index) {
	char path[STORAGE_PATH_MAX];

	if (!storage_chunk_path(path, sizeof path, root, object_id, index))
		return 0;
	return access(path, F_OK) == 0;
}

long storage_chunk_size(const char *root, const uint8_t object_id[NODE_ID_SIZE],
                        uint32_t index) {
	char path[STORAGE_PATH_MAX];
	struct stat st;

	if (!storage_chunk_path(path, sizeof path, root, object_id, index))
		return -1;
	if (stat(path, &st) != 0)
		return -1;
	return (long)st.st_size;
}

/* Path of the metadata indexed by name; rejects names containing '/'. */
static int storage_meta_path(char *out, size_t out_cap, const char *root, const char *name) {
	int n;

	if (!out || !root || !name || name[0] == '\0' || strchr(name, '/'))
		return 0;
	n = snprintf(out, out_cap, "%s/index/%s.meta", root, name);
	if (n < 0 || (size_t)n >= out_cap)
		return 0;
	return 1;
}

int storage_put_meta(const char *root, const char *name, const uint8_t *data, size_t len) {
	char dir[STORAGE_PATH_MAX];
	char path[STORAGE_PATH_MAX];
	FILE *fp;
	int n;

	if (!root || (len > 0 && !data))
		return 0;
	if (!storage_meta_path(path, sizeof path, root, name))
		return 0;
	n = snprintf(dir, sizeof dir, "%s/index", root);
	if (n < 0 || (size_t)n >= sizeof dir)
		return 0;

	if (!mkdir_ok(root) || !mkdir_ok(dir))
		return 0;

	fp = fopen(path, "wb");
	if (!fp)
		return 0;
	if (len > 0 && fwrite(data, 1, len, fp) != len) {
		fclose(fp);
		return 0;
	}
	return fclose(fp) == 0;
}

int storage_get_meta(const char *root, const char *name, uint8_t *out, size_t out_cap,
                     size_t *out_len) {
	char path[STORAGE_PATH_MAX];
	FILE *fp;
	long size;
	int rc = 0;

	if (!out || !out_len || !storage_meta_path(path, sizeof path, root, name))
		return 0;

	fp = fopen(path, "rb");
	if (!fp)
		return 0;
	if (fseek(fp, 0, SEEK_END) != 0 || (size = ftell(fp)) < 0 ||
	    (size_t)size > out_cap || fseek(fp, 0, SEEK_SET) != 0)
		goto done;
	if (size > 0 && fread(out, 1, (size_t)size, fp) != (size_t)size)
		goto done;
	*out_len = (size_t)size;
	rc = 1;
done:
	fclose(fp);
	return rc;
}
