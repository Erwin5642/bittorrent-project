#ifndef SUPERPEER_H
#define SUPERPEER_H

#include "common/config.h"
#include "common/node.h"
#include "common/protocol.h"
#include "superpeer/chord.h"
#include "superpeer/lfu.h"
#include "superpeer/metadata.h"
#include "superpeer/smr.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/**
 * @file superpeer.h
 * @brief Super Peer process: local membership, metadata index, ring, election, and SMR log.
 */

/** Capacity of the in-memory member table (no persistence). */
#define MEMBER_TABLE_MAX_SIZE 256

/** Size of the node's logical name (CLI `--name`), including the NUL. */
#define SUPERPEER_NAME_MAX 64

/** Interval between beats sent by the heartbeat thread (CP3), in seconds. */
#define HEARTBEAT_SEC 5

/** Silence after which an ALIVE member is demoted to SUSPECT, in seconds. */
#define HEARTBEAT_TIMEOUT_SEC 15

/** Interval between membership exchanges with a neighbor, in seconds. */
#define GOSSIP_SEC 1

/** Ceiling, in seconds, of the ELECTION/OK RPC per higher node during the Bully election (CP4). */
#define ELECTION_TIMEOUT_SEC 1

/** Time a CANDIDATE that received OK waits for a COORDINATOR before restarting the election (CP4), in seconds. */
#define COORDINATOR_WAIT_SEC 15

/** Initial wait before the first election at boot (CP4), so the membership can populate, in seconds. */
#define ELECTION_BOOT_GRACE_SEC 5

/**
 * @brief State of a member in the local table.
 */
typedef enum {
  MEMBER_ALIVE,   /**< Active node; received a heartbeat less than @c HEARTBEAT_TIMEOUT_SEC ago. */
  MEMBER_SUSPECT, /**< Silent for more than @c HEARTBEAT_TIMEOUT_SEC. Gossip has not confirmed yet. */
  MEMBER_FAILED,  /**< Gossip confirmed the suspicion: another Super Peer also sees it as down. */
  MEMBER_REMOVED  /**< Left via LEAVE; no longer a target of heartbeat or Gossip. */
} member_state_t;

/**
 * @brief Role of this Super Peer in the Bully election (CP4).
 */
typedef enum {
  COORD_FOLLOWER,  /**< Follows a known coordinator, or there is none yet. */
  COORD_CANDIDATE, /**< Election in progress started by this node. */
  COORD_LEADER     /**< This node is the elected coordinator. */
} coord_role_t;

/**
 * @brief Member table entry.
 */
typedef struct {
  node_id_t id;              /**< NodeID of the member. */
  uint32_t ipv4;             /**< Advertised IPv4, network byte order. */
  uint16_t port;             /**< TCP port, host byte order. */
  node_type_t node_type;     /**< PEER or SUPERPEER. */
  member_state_t state;      /**< Local state. */
  time_t last_heartbeat;     /**< Time (`time(NULL)`) of the last heartbeat. Stamped on self-insert, on JOIN, on insertion via the ring, and on every HEARTBEAT RX. */
  uint32_t version;          /**< Entry version. */
} member_t;

/**
 * @brief Fixed member table of the Super Peer.
 */
typedef struct {
  member_t entries[MEMBER_TABLE_MAX_SIZE]; /**< Occupied slots in [0, count). */
  size_t count;                            /**< Number of valid entries. */
} member_table_t;

/** Capacity of the LFU Metadata Cache region (CP5). */
#define LFU_METADATA_CAP 8

/** Size of @c superpeer_t.storage_root, including the NUL. */
#define SUPERPEER_STORAGE_PATH_MAX 64

/**
 * @brief State of the Super Peer process.
 */
typedef struct superpeer {
  node_config_t cfg;                 /**< Configuration read from the .conf. */
  node_id_t self_id;                 /**< NodeID of this Super Peer. */
  member_table_t members;            /**< Local membership. */
  metadata_table_t metadata;         /**< Local index by ObjectID. */
  chord_t chord;                     /**< Local ring. Starts with the successor equal to this node. */
  smr_log_t smr;                     /**< Operation log. @c smr_log_init at startup. */
  int listend_fd;                    /**< fd from `net_listen`, or -1. */
  char name[SUPERPEER_NAME_MAX];     /**< Logical name (`--name`), for harness logs. */
  node_id_t coordinator_id;          /**< NodeID of whoever this node considers the coordinator (CP4). */
  int has_coordinator;               /**< 1 if @c coordinator_id is valid. */
  coord_role_t coord_role;           /**< Role of this node in the Bully election. */
  int election_needed;               /**< 1 asks the election thread to run an election (CP4). */
  node_priority_t roster[CONFIG_ROSTER_MAX]; /**< Bully priority of each Super Peer in the roster (CP4). */
  size_t roster_count;               /**< Valid entries in @c roster; 0 without a roster (C1/C2). */
  pthread_mutex_t coord_lock;        /**< Serializes the coordination fields above. */
  pthread_mutex_t members_lock;      /**< Serializes JOIN/LEAVE on the table. */
  pthread_mutex_t metadata_lock;     /**< Serializes access to the metadata table. */
  pthread_mutex_t smr_lock;          /**< Serializes the log. Do not hold during connect or send. */
  lfu_cache_t metadata_cache;        /**< LFU Metadata Cache region: name -> packed record (CP5). */
  /** Invalidates the record of an ObjectID in the cache (contract C6). Student 2 calls
      it after each COMMIT and IST apply, with @c smr_lock already released. */
  void (*lfu_invalidate)(struct superpeer *sp, const uint8_t object_id[METADATA_OBJECT_ID_SIZE]);
  char storage_root[SUPERPEER_STORAGE_PATH_MAX]; /**< Chunk folder of this Super Peer: `data/storage/<port>` (CP5). */
} superpeer_t;

/**
 * @brief Zeroes the table.
 * @param table Destination; the caller allocates.
 */
void member_table_init(member_table_t *table);

/**
 * @brief Inserts or updates a member by the IP+port key.
 * @param table Destination table.
 * @param member Entry to copy.
 * @return 1 on success, 0 if null argument or full table on a new insertion.
 * @note A repeated JOIN from the same IP+port replaces the entry; it does not duplicate.
 */
int member_table_update(member_table_t *table, const member_t *member);

/**
 * @brief Inserts a member if the IP+port does not exist yet.
 * @param table Destination table.
 * @param member Entry to copy on a new insertion.
 * @return 1 if it inserted or if the address already existed, 0 if null argument or full table.
 * @note An existing entry is not rewritten. A `FAILED` stays `FAILED`.
 */
int member_table_insert_new(member_table_t *table, const member_t *member);

/**
 * @brief Merges a @c GOSSIP digest into the local table.
 *
 * The most recent observation (@c last_heartbeat) wins. A newer @c ALIVE
 * undoes @c SUSPECT. Two Super Peers that already see the same node as @c SUSPECT
 * (or one of them as @c FAILED) promote the row to @c FAILED. The node itself is
 * not demoted. @p speaker, if not null, becomes @c ALIVE: the connection proves
 * it responds.
 * @param table Local table; the caller serializes access.
 * @param self_id NodeID of this process. A row equal to it is ignored.
 * @param speaker NodeID of whoever sent the digest. Null if none.
 * @param rows Received rows. Null if @p count is 0.
 * @param count Number of @p rows.
 * @param failed_ids Destination for the NodeIDs promoted to @c FAILED in this call. May be null.
 * @param failed_cap Capacity of @p failed_ids.
 * @param failed_count Receives how many ids were written. May be null if @p failed_cap is 0.
 * @return 1 on success, 0 if @p table or @p self_id is null, or if @p failed_cap is positive with no destination.
 */
int member_apply_gossip(member_table_t *table, const node_id_t *self_id, const node_id_t *speaker,
                        const gossip_member_t *rows, unsigned count, node_id_t *failed_ids,
                        unsigned failed_cap, unsigned *failed_count);

/**
 * @brief Looks up a member by NodeID.
 * @param table Table to query.
 * @param node_id 32-byte identifier.
 * @return Pointer to the entry, or NULL if absent.
 */
const member_t *member_table_find_id(const member_table_t *table, const node_id_t *node_id);

/**
 * @brief Looks up a member by advertised address.
 * @param table Table to query.
 * @param ipv4 IPv4 in network byte order.
 * @param port TCP port in host byte order.
 * @return Pointer to the entry, or NULL if absent.
 */
const member_t *member_table_find_addr(const member_table_t *table, uint32_t ipv4, uint16_t port);

/**
 * @brief Prints the table to stdout (type, IP, port, hex NodeID, state).
 * @param table Table to print.
 */
void member_table_print(const member_table_t *table);

/**
 * @brief Loads the .conf, generates the NodeID, prints the identity, and opens the listener.
 * @param sp Super Peer state; the caller allocates.
 * @param conf_path File path (e.g. `config/sp1.conf`).
 * @param port Listen port; `0` uses the port from the .conf. It also enters the NodeID.
 * @param name Logical name for logs (`Node <name> started`); NULL becomes `"superpeer"`.
 * @return 1 on success, 0 if config, identity, table, lock, or bind fails.
 * @note Includes the node itself as @c MEMBER_ALIVE. The bind uses @p port (or the one from the
 *       .conf) on all interfaces; the config `ip` only enters the NodeID.
 *       The metadata table starts empty. @c metadata_lock is independent of
 *       @c members_lock. The ring starts with a single node: the successor is this process.
 */
int superpeer_init(superpeer_t *sp, const char *conf_path, uint16_t port, const char *name);

/**
 * @brief Validates a JOIN and fills ACK or ERROR.
 * @param sp Super Peer state.
 * @param hdr Header of the received message.
 * @param join Already-unpacked payload.
 * @param ack Filled if the JOIN is accepted.
 * @param err Filled if the JOIN is rejected.
 * @return 1 to reply ACK, 0 to reply ERROR.
 */
int superpeer_handle_join(superpeer_t *sp, const pl_header *hdr, const join_t *join, ack_t *ack, error_t *err);

/**
 * @brief Processes LEAVE: marks the member as @c MEMBER_REMOVED (if it exists) and fills ACK.
 * @param sp Super Peer state.
 * @param hdr Header of the received message.
 * @param leave Already-unpacked payload.
 * @param ack Filled with the NodeID of whoever left.
 * @return 1 to reply ACK (always, if the pointers are valid).
 */
int superpeer_handle_leave(superpeer_t *sp, const pl_header *hdr, const leave_t *leave, ack_t *ack);

/**
 * @brief Validates a STORE and writes the record to the metadata table.
 *
 * The payload is the @c metadata_pack layout, still raw. @c owner must be the
 * header's @c src_node. A full table on a new insertion replies with code 6.
 * @param sp Super Peer state.
 * @param hdr Header of the received message.
 * @param payload Record bytes, without the message header.
 * @param payload_len Size of @p payload, usually @c hdr->pl_size.
 * @param ack Filled with the NodeID of the publisher, if the STORE is accepted.
 * @param err Filled if the STORE is rejected.
 * @return 1 to reply ACK, 0 to reply ERROR.
 * @note The caller holds @c metadata_lock. Success prints the record to stdout
 *       (`File`, `Size`, `ObjectID`, `Chunks`, `Chunk i`).
 */
int superpeer_handle_store(superpeer_t *sp, const pl_header *hdr, const uint8_t *payload,
                           size_t payload_len, ack_t *ack, error_t *err);

/**
 * @brief `net_accept` loop: each connection goes to a detached thread (no pool).
 * @param sp Already-initialized Super Peer (valid `listend_fd`).
 * @return 0 if @p sp or the listen fd is invalid. Does not return on the happy path.
 * @note PING → PONG (log `RX PING`); JOIN → ACK/ERROR; LEAVE → ACK;
 *       STORE → ACK/ERROR; LOOKUP → STORE/ERROR; DOWNLOAD_REP → ACK/ERROR;
 *       DOWNLOAD_REQ → DOWNLOAD_REP/ERROR; CLOSEST_PRECEDING, GET_PREDECESSOR
 *       and GET_SUCCESSORS → the same type, read from the ring; NOTIFY → ACK.
 *       FIND_SUCCESSOR → the path to the owner of the ObjectID, in the same type.
 *       Chunks are stored in `data/storage/<port>`.
 *       Invalid version or @c NET_CLOSED: closes the fd without replying.
 *       Other types: ERROR 3.
 *       No limit on simultaneous connections nor I/O timeout (MVP). If
 *       `pthread_create` fails, the connection is handled on the accept thread.
 *       Before the loop, a maintenance thread runs `join`, `stabilize`,
 *       `notify`, `fix_fingers`, and `check_predecessor` without delaying `accept`.
 *       Without a bootstrap it does not open a socket. `fix_fingers` advances one index per
 *       second. A failing ring RPC removes the node with `chord_drop_node`.
 *       Another thread sends HEARTBEAT and marks as SUSPECT whoever went silent.
 *       A third exchanges GOSSIP with a neighbor every @c GOSSIP_SEC and promotes
 *       to FAILED whoever two Super Peers already suspect. A fourth drives the election.
 */
int superpeer_run(superpeer_t *sp);

#endif
