#ifndef DOWNLOAD_H
#define DOWNLOAD_H

#include "../common/node.h"

#include <stdint.h>

/**
 * @file download.h
 * @brief CP2 download pipeline: reassembles and verifies a file from storage.
 *
 * Resolves `name → metadata` through the local index (the same role as
 * `LOOKUP`, since upload and download run on the same machine), reads the
 * chunks from storage, decompresses (LZ4), validates the SHA-256 of each chunk
 * and of the reassembled file against the `ObjectID`, and writes output
 * identical to the original.
 */

/**
 * @brief Downloads (reassembles) a published file, verifying integrity.
 * @param name Logical name of the file (as in the upload).
 * @param output Path of the output file to write.
 * @param storage_root Root directory of the local storage.
 * @return 1 on success, 0 if metadata/chunk is missing, SHA-256 verification
 *         fails, or an I/O error occurs.
 */
int download_file(const char *name, const char *output, const char *storage_root);

/**
 * @brief Downloads a file from the Super Peer: LOOKUP and DOWNLOAD_REQ in parallel.
 *
 * The name becomes a LOOKUP. Each chunk requests a DOWNLOAD_REP, is decompressed,
 * and has its SHA-256 checked against the metadata; the SHA-256 of the
 * reassembled file is checked against the ObjectID.
 * @param host IPv4 of the Super Peer.
 * @param port TCP port of the Super Peer.
 * @param self NodeID of the requester (becomes @c src_node).
 * @param name Logical name of the file.
 * @param output Path of the output file.
 * @return 1 on success, 0 if the LOOKUP fails, a chunk is missing, or the SHA-256 does not match.
 */
int download_from_superpeer(const char *host, uint16_t port, const node_id_t *self,
                            const char *name, const char *output);

#endif
