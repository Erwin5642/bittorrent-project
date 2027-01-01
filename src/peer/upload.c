/*
 * upload.c — CP2 upload pipeline.
 * file -> SHA-256 (ObjectID + per-chunk hash) -> LZ4 -> local storage
 * -> file_metadata_t (for the peer to send via STORE).
 * upload_send_chunks delivers the already-compressed blocks to the Super Peer.
 * Compression + writing of chunks is parallel (thread pool): each worker
 * handles a subset of indices, writing distinct chunk files.
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../include/peer/upload.h"
#include "../../include/peer/file_pipeline.h"
#include "../../include/peer/storage.h"
#include "../../include/common/compression.h"
#include <netinet/in.h>

#include "../../include/common/network.h"
#include "../../include/common/node.h"
#include "../../include/common/protocol.h"

_Static_assert(CHUNK_SIZE == CHUNK_PLAIN_MAX, "CHUNK_SIZE and CHUNK_PLAIN_MAX diverged");

/** Number of threads for parallel chunk compression/writing. */
#define TRANSFER_WORKERS 4

/* Last component of a path ("dir/sub/a.pdf" -> "a.pdf"). */
static const char *base_name(const char *path) {
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

/* Reads the whole file into an allocated buffer; fills out and len. Returns 1/0. */
static int read_file(const char *path, uint8_t **out, size_t *len) {
	FILE *fp;
	long size;
	uint8_t *buf = NULL;
	int rc = 0;

	fp = fopen(path, "rb");
	if (!fp)
		return 0;
	if (fseek(fp, 0, SEEK_END) != 0 || (size = ftell(fp)) < 0 ||
	    fseek(fp, 0, SEEK_SET) != 0)
		goto done;
	if (size > 0) {
		buf = malloc((size_t)size);
		if (!buf || fread(buf, 1, (size_t)size, fp) != (size_t)size)
			goto done;
	}
	*out = buf;
	*len = (size_t)size;
	buf = NULL; /* ownership transferred */
	rc = 1;
done:
	free(buf);
	fclose(fp);
	return rc;
}

/* Worker job: chunks start, start+workers, ... */
typedef struct {
	const char *root;
	const uint8_t *data;
	size_t len;
	const uint8_t *object_id;
	uint32_t start;
	uint32_t workers;
	uint32_t chunk_count;
	int ok;
} ul_task_t;

/* Compresses and writes the worker's chunks to storage. */
static void *ul_worker(void *arg) {
	ul_task_t *t = arg;
	size_t comp_cap = lz4_compress_bound(CHUNK_SIZE);
	uint8_t *comp = comp_cap ? malloc(comp_cap) : NULL;
	uint32_t i;

	if (!comp) {
		t->ok = 0;
		return NULL;
	}
	for (i = t->start; i < t->chunk_count; i += t->workers) {
		size_t off = (size_t)i * CHUNK_SIZE;
		size_t clen = t->len - off < CHUNK_SIZE ? t->len - off : CHUNK_SIZE;
		size_t comp_len = 0;

		if (lz4_compress(t->data + off, clen, comp, comp_cap, &comp_len) != COMP_OK ||
		    !storage_put_chunk(t->root, t->object_id, i, comp, comp_len)) {
			free(comp);
			t->ok = 0;
			return NULL;
		}
	}
	free(comp);
	t->ok = 1;
	return NULL;
}

/* Compresses and writes all chunks in parallel. 1 if all workers succeed. */
static int store_chunks(const char *root, const uint8_t *data, size_t len,
                        const uint8_t *object_id, uint32_t chunk_count) {
	pthread_t th[TRANSFER_WORKERS];
	ul_task_t task[TRANSFER_WORKERS];
	uint32_t nw = chunk_count < TRANSFER_WORKERS ? chunk_count : TRANSFER_WORKERS;
	uint32_t spawned = 0;
	uint32_t w;
	int all_ok = 1;

	for (w = 0; w < nw; w++) {
		task[w] = (ul_task_t){root, data, len, object_id, w, nw, chunk_count, 0};
		if (pthread_create(&th[w], NULL, ul_worker, &task[w]) != 0) {
			all_ok = 0;
			break;
		}
		spawned++;
	}
	for (w = 0; w < spawned; w++) {
		pthread_join(th[w], NULL);
		if (!task[w].ok)
			all_ok = 0;
	}
	return all_ok;
}

int upload_prepare(const char *path, const char *storage_root,
                   const node_id_t *owner, file_metadata_t *out_meta) {
	uint8_t *buf = NULL;
	size_t len = 0;
	file_fragmentation_t frag;
	int rc = 0;

	if (!path || !storage_root || !owner || !out_meta)
		return 0;

	memset(&frag, 0, sizeof frag);
	if (!read_file(path, &buf, &len))
		return 0;

	/* ObjectID + hash of each chunk (original bytes). */
	if (!fragment_buffer(buf, len, &frag))
		goto done;

	/* Compresses and writes the chunks in parallel. */
	if (frag.chunk_count > 0 &&
	    !store_chunks(storage_root, buf, len, frag.object_id, frag.chunk_count))
		goto done;

	/* Builds the metadata; takes ownership of the hash tail from fragmentation. */
	metadata_init(out_meta);
	memcpy(out_meta->object_id, frag.object_id, METADATA_OBJECT_ID_SIZE);
	snprintf(out_meta->filename, METADATA_FILENAME_MAX, "%s", base_name(path));
	out_meta->size = (uint64_t)len;
	out_meta->chunk_count = frag.chunk_count;
	out_meta->version = 1;
	memcpy(out_meta->owner.bytes, owner->bytes, NODE_ID_SIZE);
	out_meta->chunk_hashes = frag.chunk_hashes;
	frag.chunk_hashes = NULL; /* ownership transferred to out_meta */

	rc = 1;

done:
	free(buf);
	file_fragmentation_release(&frag); /* no-op if ownership was already transferred */
	return rc;
}

void upload_print_report(const file_metadata_t *meta) {
	char hex[NODE_ID_HEX_SIZE];
	node_id_t oid;
	uint32_t i;

	if (!meta)
		return;

	memcpy(oid.bytes, meta->object_id, NODE_ID_SIZE);
	node_id_to_hex(&oid, hex, sizeof hex);

	printf("File: %s\n", meta->filename);
	printf("Size: %llu bytes\n", (unsigned long long)meta->size);
	printf("ObjectID: %s\n", hex);
	printf("Chunks: %u\n", meta->chunk_count);
	for (i = 0; i < meta->chunk_count; i++) {
		node_id_t ch;
		memcpy(ch.bytes, meta->chunk_hashes + (size_t)i * NODE_ID_SIZE, NODE_ID_SIZE);
		node_id_to_hex(&ch, hex, sizeof hex);
		printf("Chunk %u: %s\n", i, hex);
	}
	printf("Compression: LZ4\n");
	fflush(stdout);
}

/* One worker: chunks start, start+workers, ... each on its own connection. */
typedef struct {
	const char *host;
	uint16_t port;
	const node_id_t *self;
	const file_metadata_t *meta;
	const char *root;
	uint32_t start;
	uint32_t workers;
	int ok;
} send_task_t;

static int send_one_chunk(const send_task_t *t, uint32_t index) {
	size_t off = (size_t)index * CHUNK_SIZE;
	size_t plain = t->meta->size - off < CHUNK_SIZE ? (size_t)(t->meta->size - off) : CHUNK_SIZE;
	size_t comp_cap = lz4_compress_bound(CHUNK_SIZE);
	uint8_t *comp = NULL;
	uint8_t *wire = NULL;
	uint8_t *frame = NULL;
	size_t comp_len = 0;
	ssize_t wire_len;
	pl_header hdr;
	int fd = -1;
	int ok = 0;

	if (plain == 0 || plain > UINT32_MAX || comp_cap == 0)
		return 0;
	comp = malloc(comp_cap);
	if (!comp || !storage_get_chunk(t->root, t->meta->object_id, index, comp, comp_cap, &comp_len) ||
	    comp_len == 0 || comp_len > UINT32_MAX)
		goto done;

	wire_len = (ssize_t)download_rep_wire_size((uint32_t)comp_len);
	if (wire_len <= 0)
		goto done;
	wire = malloc((size_t)wire_len);
	frame = malloc((size_t)HEADER_SIZE + (size_t)wire_len);
	if (!wire || !frame)
		goto done;
	if (download_rep_pack(t->meta->object_id, index, (uint32_t)plain, comp, (uint32_t)comp_len,
	                      wire, (size_t)wire_len) != wire_len)
		goto done;

	fd = net_connect(t->host, t->port);
	if (fd < 0)
		goto done;

	memset(&hdr, 0, sizeof hdr);
	hdr.protocol_ver = PROTOCOL_VER;
	hdr.msg_type = DOWNLOAD_REP;
	hdr.time = (uint64_t)time(NULL);
	hdr.pl_size = (uint32_t)wire_len;
	memcpy(hdr.src_node, t->self->bytes, NODE_ID_SIZE);

	if (simple_send(fd, frame, wire, (uint32_t)wire_len, &hdr) == NET_OK) {
		uint8_t reply[MAX_CONTROL_PAYLOAD_SZ];
		msg_t r = simple_recv(fd, reply, sizeof reply);
		ok = r.status == NET_OK && r.header.msg_type == ACK;
	}

done:
	if (fd >= 0)
		net_close(fd);
	free(frame);
	free(wire);
	free(comp);
	return ok;
}

static void *send_worker(void *arg) {
	send_task_t *t = arg;
	uint32_t i;

	for (i = t->start; i < t->meta->chunk_count; i += t->workers) {
		if (!send_one_chunk(t, i)) {
			t->ok = 0;
			return NULL;
		}
	}
	t->ok = 1;
	return NULL;
}

int upload_send_chunks(const char *host, uint16_t port, const node_id_t *self,
                       const file_metadata_t *meta, const char *storage_root) {
	pthread_t th[TRANSFER_WORKERS];
	send_task_t task[TRANSFER_WORKERS];
	uint32_t nw;
	uint32_t spawned = 0;
	uint32_t w;
	int all_ok = 1;

	if (!host || !self || !meta || !storage_root || port == 0)
		return 0;
	if (meta->chunk_count == 0)
		return 1;

	nw = meta->chunk_count < TRANSFER_WORKERS ? meta->chunk_count : TRANSFER_WORKERS;
	for (w = 0; w < nw; w++) {
		task[w] = (send_task_t){host, port, self, meta, storage_root, w, nw, 0};
		if (pthread_create(&th[w], NULL, send_worker, &task[w]) != 0) {
			all_ok = 0;
			break;
		}
		spawned++;
	}
	for (w = 0; w < spawned; w++) {
		pthread_join(th[w], NULL);
		if (!task[w].ok)
			all_ok = 0;
	}
	return all_ok && spawned == nw;
}
