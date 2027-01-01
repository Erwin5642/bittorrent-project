#ifndef REPLICA_H
#define REPLICA_H

#include "../common/node.h"
#include "../common/protocol.h"

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @file replica.h
 * @brief Replicas of a file's chunks (CP5).
 *
 * The chunks of an ObjectID live on the owner of that ObjectID in the Chord
 * ring and on its successors, up to @c REPLICATION_FACTOR distinct Super Peers.
 * Any client finds these nodes from an entry Super Peer, using
 * @c FIND_SUCCESSOR and @c GET_SUCCESSORS, without knowing who received the upload.
 */

/** Copies of each chunk on distinct Super Peers (`ReplicationFactor` in the spec). */
#define REPLICATION_FACTOR 3

/** Maximum wait for a Super Peer response in replica RPCs, in seconds. */
#define REPLICA_TIMEOUT_SEC 3

/**
 * @brief Address of a Super Peer that stores (or should store) the chunks.
 */
typedef struct {
  char host[INET_ADDRSTRLEN]; /**< IPv4 as text. */
  uint16_t port;              /**< TCP port, host byte order. */
} replica_endpoint_t;

/**
 * @brief Builds the replica list: the owner, then its successors.
 *
 * Repeated addresses are included only once. With @p entry_host, the entry
 * Super Peer goes at the end if it is not already in the list: on download it
 * is the last attempt, for chunks written before the replica existed.
 * @param owner Owner of the ObjectID, or NULL if the lookup failed.
 * @param succ Successors of the owner, or NULL.
 * @param succ_count Number of entries in @p succ.
 * @param factor Maximum number of nodes from the ring (owner + successors).
 * @param entry_host Entry Super Peer, or NULL to not include it.
 * @param entry_port Port of the entry Super Peer.
 * @param out Destination; the caller allocates @p cap entries.
 * @param cap Capacity of @p out.
 * @return Number of entries written to @p out.
 */
size_t replica_merge(const chord_peer_t *owner, const chord_peer_t *succ, unsigned succ_count,
                     size_t factor, const char *entry_host, uint16_t entry_port,
                     replica_endpoint_t *out, size_t cap);

/**
 * @brief Asks the ring who stores the chunks of an ObjectID.
 *
 * @c FIND_SUCCESSOR on the entry Super Peer gives the owner; @c GET_SUCCESSORS on
 * the owner gives the successors. If the lookup fails, the list is just the
 * entry Super Peer, which is the behavior from before the replica.
 * @param host Entry Super Peer.
 * @param port Port of the entry Super Peer.
 * @param self NodeID of the asker (becomes @c src_node).
 * @param object_id ObjectID of the file.
 * @param include_entry 1 to put the entry Super Peer at the end (download).
 * @param out Destination; the caller allocates @p cap entries.
 * @param cap Capacity of @p out.
 * @return Number of entries written to @p out; 0 only on invalid argument.
 */
size_t replica_holders(const char *host, uint16_t port, const node_id_t *self,
                       const uint8_t object_id[METADATA_OBJECT_ID_SIZE], int include_entry,
                       replica_endpoint_t *out, size_t cap);

/**
 * @brief Sets send and receive timeouts on an already connected socket.
 * @param fd Socket.
 * @param seconds Maximum time for each @c send / @c recv.
 */
void replica_set_timeout(int fd, int seconds);

#endif
