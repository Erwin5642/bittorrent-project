#ifndef NODE_H
#define NODE_H

#include <stddef.h>
#include <stdint.h>

/**
 * @file node.h
 * @brief Node identity and UUID.
 */

/** Size of the NodeID / SHA-256 digest, in bytes. */
#define NODE_ID_SIZE 32

/** Size of the random UUID used to generate the NodeID, in bytes. */
#define NODE_UUID_SIZE 16

/** Size of the hex NodeID buffer, including the terminating NUL. */
#define NODE_ID_HEX_SIZE ((NODE_ID_SIZE * 2) + 1)

/**
 * @brief SHA-256 node identifier (32 bytes).
 *
 * Spec formula: NodeID = SHA256(IP || Port || UUID).
 */
typedef struct {
  uint8_t bytes[NODE_ID_SIZE]; /**< Raw digest, not a hex string. */
} node_id_t;

/**
 * @brief 16-byte UUID concatenated when generating the NodeID.
 */
typedef struct {
  uint8_t bytes[NODE_UUID_SIZE]; /**< Random bytes (e.g. /dev/urandom). */
} node_uuid_t;

/**
 * @brief Role of the process in the hybrid network.
 */
typedef enum {
  PEER,      /**< Client: upload/download and local storage. */
  SUPERPEER  /**< Overlay node: membership, metadata, Chord, etc. */
} node_type_t;

/**
 * @brief Computes the SHA-256 of a buffer.
 * @param in Input bytes.
 * @param len Size of @p in in bytes.
 * @param out 32-byte digest; the caller allocates.
 * @return 1 on success, 0 if OpenSSL fails.
 */
int sha256(const uint8_t *in, const size_t len, uint8_t out[NODE_ID_SIZE]);

/**
 * @brief Fills a UUID with random bytes.
 * @param uuid Destination; the caller allocates.
 * @return 1 on success, 0 if the random read fails.
 */
int node_uuid_random(node_uuid_t *uuid);

/**
 * @brief Generates NodeID = SHA256(IP || Port || UUID).
 * @param ipv4 Advertised IPv4, network byte order.
 * @param port TCP port, host byte order (converted in the hash).
 * @param uuid Already-filled 16-byte UUID.
 * @param out Resulting NodeID; the caller allocates.
 * @return 1 on success, 0 if the hash fails.
 */
int node_id_generate(const uint32_t ipv4, const uint16_t port, const node_uuid_t *uuid, node_id_t *out);

/**
 * @brief Generates a stable NodeID, SHA256(IP || Port), without a UUID.
 * @param ipv4 Advertised IPv4, network byte order.
 * @param port Listening TCP port, host byte order (converted in the hash).
 * @param out Resulting NodeID; the caller allocates.
 * @return 1 on success, 0 if @p out is null or the hash fails.
 * @note The same endpoint yields the same identifier on every run. The peer
 *       keeps using @c node_id_generate, which includes a UUID.
 */
int node_id_from_endpoint(uint32_t ipv4, uint16_t port, node_id_t *out);

/**
 * @brief Compares two NodeIDs in byte-by-byte lexicographic order.
 * @param a First NodeID.
 * @param b Second NodeID.
 * @return Negative if @p a is smaller, 0 if equal, positive if @p a is larger.
 *         A null pointer counts as smaller than a valid NodeID.
 * @note Basis of the Chord ordering in CP3; on the wire the ID remains the raw 32 bytes.
 */
int node_id_cmp(const node_id_t *a, const node_id_t *b);

/**
 * @brief Writes the NodeID as 64 lowercase hexadecimal characters + NUL.
 * @param id Source NodeID.
 * @param out Destination buffer; the caller allocates.
 * @param out_len Size of @p out in bytes (minimum @c NODE_ID_HEX_SIZE).
 * @return 1 on success, 0 on null argument or short buffer.
 */
int node_id_to_hex(const node_id_t *id, char *out, size_t out_len);

#endif
