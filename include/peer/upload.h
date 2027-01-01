#ifndef UPLOAD_H
#define UPLOAD_H

#include "../common/node.h"
#include "../common/protocol.h"

/**
 * @file upload.h
 * @brief CP2 upload pipeline: fragments, compresses, stores, and builds the metadata.
 *
 * Combines the Student 1 stages (fragmentation, LZ4, storage) and produces the
 * @c file_metadata_t that the `peer` sends to the Super Peer via `STORE`. It does
 * not handle the network part — that stays in the `peer` (CLI), to keep the
 * pipeline testable.
 */

/**
 * @brief Runs the local upload pipeline for a file.
 *
 * Reads the file, computes the `ObjectID` and the chunk hashes (over the
 * original bytes), compresses each chunk with LZ4 and writes it to the local
 * storage, and fills @p out_meta (ObjectID, name, size, chunk_count, hashes, owner).
 * @param path Path of the file to publish.
 * @param storage_root Root directory of the local storage.
 * @param owner NodeID of the publisher (goes into @c out_meta->owner).
 * @param out_meta Receives the metadata; the caller releases it with @c metadata_release.
 * @return 1 on success, 0 on I/O, compression, storage, or allocation error.
 */
int upload_prepare(const char *path, const char *storage_root,
                   const node_id_t *owner, file_metadata_t *out_meta);

/**
 * @brief Prints the CP2 verification report (File/Size/ObjectID/Chunks/...).
 * @param meta Metadata filled by @c upload_prepare.
 */
void upload_print_report(const file_metadata_t *meta);

/**
 * @brief Sends the already-compressed chunks to the Super Peer, one DOWNLOAD_REP per chunk.
 *
 * Reads the blocks written by @c upload_prepare and delivers them in parallel.
 * Each worker opens its own connection. The metadata STORE is the caller's
 * responsibility and must have been accepted beforehand: the Super Peer refuses
 * a chunk with no record.
 * @param host IPv4 of the Super Peer.
 * @param port TCP port of the Super Peer.
 * @param self NodeID of the sender (becomes @c src_node).
 * @param meta Metadata already accepted by the STORE.
 * @param storage_root Directory to read the compressed chunks from.
 * @return 1 if all chunks were acknowledged with ACK, 0 on network or I/O failure.
 */
int upload_send_chunks(const char *host, uint16_t port, const node_id_t *self,
                       const file_metadata_t *meta, const char *storage_root);

#endif
