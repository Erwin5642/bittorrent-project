#ifndef PROTOCOL_H
#define PROTOCOL_H

#include "node.h"

#include <stdint.h>
#include <sys/types.h>

/**
 * @file protocol.h
 * @brief TCP framing, standard header, control payloads, metadata, and Chord nodes on the wire.
 *
 * Every message on the wire is @c HEADER_SIZE bytes of header (big-endian) followed by
 * @c pl_size bytes of payload. The header carries a CRC32 of the payload. Serialization
 * is explicit (pack/unpack), never a @c send of the in-memory struct, so that host
 * padding and endianness do not leak.
 */

/** Fixed size of the serialized header, in bytes (sum of the @c pl_header fields). */
#define HEADER_SIZE 99
/** Ceiling on payload bytes accepted for control messages. */
#define MAX_CONTROL_PAYLOAD_SZ 4096
/**
 * @brief Maximum size of the original chunk in CP2, in bytes (4 MiB).
 *
 * Equal to @c CHUNK_SIZE in @c file_pipeline.h. The two must match:
 * the data ceiling below fits exactly one chunk of this size, compressed.
 */
#define CHUNK_PLAIN_MAX (4u * 1024u * 1024u)
/**
 * @brief Fixed prefix of @c DOWNLOAD_REP, in bytes.
 *
 * object_id (32) + chunk_index (4) + original_len (4) + comp_len (4) = 44.
 * The LZ4 bytes follow.
 */
#define CHUNK_WIRE_PREFIX 44u
/**
 * @brief Payload ceiling for data messages (STORE, LOOKUP, DOWNLOAD_*).
 *
 * Fits one @c CHUNK_PLAIN_MAX chunk after LZ4 (bound = n + n/255 + 16) plus
 * the @c DOWNLOAD_REP prefix. Control messages remain at
 * @c MAX_CONTROL_PAYLOAD_SZ.
 */
#define MAX_DATA_PAYLOAD_SZ (CHUNK_WIRE_PREFIX + CHUNK_PLAIN_MAX + (CHUNK_PLAIN_MAX / 255u) + 16u)
/** Fixed payload of @c DOWNLOAD_REQ: object_id (32) + chunk_index (4). */
#define DOWNLOAD_REQ_WIRE_SIZE 36u
/** Framing version in the first header byte (`!BH` on the wire). */
#define PROTOCOL_VER 1

/**
 * @brief Protocol message types.
 *
 * Covers all checkpoints; CP1 exercises only the control subset
 * (@c JOIN, @c PING, @c PONG, @c LEAVE, @c ACK, @c ERROR). @c MSG_TYPE_MAX is a
 * sentinel for range validation and table sizing.
 */
enum message_type{
	JOIN = 0,        /**< Node joining the network (payload @c join_t). */
	PING = 1,        /**< Connectivity probe, no payload. */
	PONG = 2,        /**< Reply to @c PING, no payload. */
	LEAVE = 3,       /**< Node leaving the network (payload @c leave_t). */
	LOOKUP,          /**< Resource lookup in the DHT (CP3). */
	STORE,           /**< Metadata storage (CP2). */
	DOWNLOAD_REQ,    /**< Download request (CP2, variable payload). */
	DOWNLOAD_REP,    /**< Download reply (CP2, variable payload). */
	PREPARE,         /**< Phase 1 of 2PC (CP5). */
	COMMIT,          /**< 2PC commit (CP5). */
	ABORT,           /**< 2PC abort (CP5). */
	HEARTBEAT,       /**< Failure-detection beat (CP4). */
	GOSSIP,          /**< Membership dissemination (variable payload). */
	ELECTION,        /**< Bully election message (CP4). */
	OK,              /**< Positive reply in the Bully election (CP4). */
	COORDINATOR,     /**< Announcement of the elected coordinator (CP4). */
	SNAPSHOT,        /**< State snapshot (CP5, variable payload). */
	STATE_TRANSFER,  /**< Incremental state transfer (CP5, variable payload). */
	ACK,             /**< Acknowledgement (payload @c ack_t). */
	ERROR,           /**< Error (payload @c error_t). */
	CLOSEST_PRECEDING, /**< Next Chord hop for an identifier. */
	GET_PREDECESSOR, /**< Requests the predecessor on the ring. */
	GET_SUCCESSORS,  /**< Requests the successor list. */
	NOTIFY,          /**< Notifies the successor about a newly arrived node (payload @c chord_peer_t). */
	FIND_SUCCESSOR,  /**< Lookup path to the owner of an ObjectID. */
	LOG_APPEND,      /**< An operation log entry (CP4, variable payload). */
	GET_STATE,       /**< Super Peer state for the client (CP4): empty request, text reply. */
	PUT,             /**< Client request to seal a PUT in the operation log (CP4). */
	MSG_TYPE_MAX,    /**< Sentinel: number of valid types. */
};

/**
 * @brief Human-readable name of a message type, for logging.
 * @param t Value of @c message_type.
 * @return Static string (e.g. "JOIN"); "UNKNOWN" if out of range.
 */
const char *message_type_name(uint16_t t);

/**
 * @brief Standard header, common to every message.
 *
 * Wire layout (big-endian, @c HEADER_SIZE = 99 bytes):
 * off 0 `protocol_ver`(1), 1 `msg_type`(2), 3 `src_node`(32), 35 `dst_node`(32),
 * 67 `trsc_id`(16), 83 `time`(8), 91 `pl_size`(4), 95 `checksum`(4).
 */
typedef struct payloadHeader{
	uint8_t protocol_ver;  /**< Protocol version; must be @c PROTOCOL_VER. */
	uint16_t msg_type;     /**< Message type (@c message_type). */
	uint8_t src_node[32];  /**< NodeID of the source (32 raw bytes). */
	uint8_t dst_node[32];  /**< NodeID of the destination (32 raw bytes). */
	uint8_t trsc_id[16];   /**< 128-bit TransactionID. */
	uint64_t time;         /**< Unix timestamp of the source. */
	uint32_t pl_size;      /**< Payload bytes after the header. */
	uint32_t checksum;     /**< CRC32 of the payload. */
}pl_header;

/**
 * @brief Result of a @c recv: header, deserialized payload, and status.
 */
typedef struct message_struct{
	pl_header header;  /**< Received header. */
	void* payload;     /**< Points to the filled payload struct, or NULL. */
	uint8_t status;    /**< @c NET_OK, @c NET_ERROR, or @c NET_CLOSED. */
}msg_t;

/**
 * @brief JOIN payload (39 bytes): identity and advertised address of the joiner.
 */
typedef struct joinPayload{
	uint8_t node_id[32];  /**< NodeID of the joiner; must match @c src_node. */
	uint32_t ipv4;        /**< Advertised IPv4, network byte order. */
	uint16_t port;        /**< Advertised port, big-endian on the wire. */
	uint8_t node_type;    /**< 0 = peer, 1 = superpeer. */
}join_t;

/**
 * @brief LEAVE payload: NodeID of whoever leaves (32 bytes).
 */
typedef struct leavePayload{
	uint8_t node_id[32];  /**< NodeID of whoever is leaving. */
}leave_t;

/**
 * @brief ACK payload: acknowledged NodeID (32 bytes).
 */
typedef struct ackPayload{
	uint8_t node_id[32];  /**< Acknowledged NodeID (the joiner's). */
}ack_t;

/**
 * @brief ERROR payload (68 bytes): code and reason.
 */
typedef struct errorPayload{
	uint32_t code;       /**< 1 malformed, 2 members full, 3 unsupported, 4 invalid type, 6 metadata full. */
	uint8_t reason[64];  /**< UTF-8 text, NUL-padded. */
}error_t;

/*
int pack_join(const join_t* in_st, uint8_t* out_msg);
int unpack_join(join_t* out_st, const uint8_t* in_msg);
int pack_ack(const ack_t* in_st, uint8_t* out_msg);
int unpack_ack(ack_t* out_st, const uint8_t* in_msg);
int pack_error(const error_t* in_st, uint8_t* out_msg);
int unpack_error(error_t* out_st, const uint8_t* in_msg);
int unpack_header(pl_header* out_st, const uint8_t* in_msg);
int pack_header(const pl_header* in_st, uint8_t* out_st);
*/

/**
 * @brief Serializes the header and control payload and writes the payload CRC32.
 *
 * Packs the payload according to @c hdr->msg_type, computes the CRC32 of those bytes,
 * fills @c hdr->checksum, and serializes the header at the start of @p out_buf.
 * @param out_buf Destination of the complete message.
 * @param out_cap Capacity of @p out_buf, in bytes. Must fit @c HEADER_SIZE + @c pl_size.
 * @param payload Payload struct (@c join_t, @c ack_t, ...) or NULL for PING/PONG.
 * @param hdr Header with @c msg_type and @c pl_size already set; @c checksum is filled here.
 * @return Bytes written (@c HEADER_SIZE + payload), or @c -1 if type, size, or buffer are invalid.
 */
ssize_t serialize_message(uint8_t *out_buf, size_t out_cap, const void *payload, pl_header *hdr);

/**
 * @brief Deserializes an already-received message: header, CRC32, and payload.
 *
 * Reads the header in @p in_buf, checks the payload CRC32, and only then unpacks
 * the type (@c JOIN, @c LEAVE, @c ACK, @c ERROR). PING/PONG have no payload.
 * @c STORE, @c LOOKUP, @c DOWNLOAD_REQ, @c DOWNLOAD_REP, and @c LOG_APPEND pass
 * through with the raw payload: the handler deserializes. The ceiling for these types is
 * @c MAX_DATA_PAYLOAD_SZ.
 * @param in_buf Complete message: @c HEADER_SIZE bytes of header followed by the payload.
 * @param buf_len Valid bytes in @p in_buf. Must cover @c HEADER_SIZE + @c pl_size.
 * @param out_hdr Receives the header; the caller allocates.
 * @param out_payload Receives the type's struct (@c join_t, ...). NULL for PING/PONG.
 * @return @c NET_OK, @c NET_CORRUPTED_MSG if the CRC fails, or @c NET_ERROR.
 */
int deserialize_message(const uint8_t *in_buf, size_t buf_len, pl_header *out_hdr, void *out_payload);

/**
 * @brief Serializes header+control payload and sends in a single @c send_all.
 *
 * Packs the payload according to @c msg_type, computes the payload CRC32,
 * fills @c checksum, serializes the header, and sends @c HEADER_SIZE + @c pl_size bytes.
 * @param fd Connected socket.
 * @param out_msg_buffer Working buffer.
 * @param buf_size Capacity of @p out_msg_buffer, in bytes. Must fit @c HEADER_SIZE + @c pl_size.
 * @param msg_payload Payload struct (@c join_t, @c ack_t, ...) or NULL for PING/PONG.
 * @param msg_header Header with @c msg_type and @c pl_size already set; @c checksum is filled here.
 * @return @c NET_OK on success, @c NET_ERROR on invalid type/size, short buffer, or send error.
 */
int send_message(int fd, uint8_t *out_msg_buffer, size_t buf_size, const void *msg_payload,
                 pl_header *msg_header);

/**
 * @brief Receives a message, validates the CRC32, and deserializes the control payload.
 *
 * Reads the header, checks @c PROTOCOL_VER, the type, and @c pl_size, reads the whole
 * payload, and validates the CRC32. Control messages (@c JOIN, @c LEAVE, @c ACK, @c ERROR)
 * go to @p struct_payload. @c STORE, @c LOOKUP, @c DOWNLOAD_REQ,
 * @c DOWNLOAD_REP, and @c LOG_APPEND stay raw in @p in_msg_buffer, up to
 * @c MAX_DATA_PAYLOAD_SZ.
 * @param fd Connected socket.
 * @param in_msg_buffer Working buffer for the raw payload. For
 *        @c DOWNLOAD_REP it must fit @c MAX_DATA_PAYLOAD_SZ.
 * @param in_buf_size Capacity of @p in_msg_buffer, in bytes. A larger @c pl_size is rejected.
 * @param struct_payload Destination of the deserialized struct; the caller allocates. Ignored for PING/PONG.
 * @param struct_size Capacity of @p struct_payload, in bytes. Must fit the struct of the received type.
 * @return @c msg_t with @c status @c NET_OK, @c NET_ERROR (version/type/size/CRC/buffer), or @c NET_CLOSED.
 */
msg_t recv_message(int fd, uint8_t *in_msg_buffer, size_t in_buf_size, void *struct_payload,
                   size_t struct_size);

/**
 * @brief Sends a header followed by an already-packed byte payload.
 *
 * Control messages stay at the @c MAX_CONTROL_PAYLOAD_SZ ceiling. @c STORE, @c LOOKUP,
 * @c DOWNLOAD_REQ, @c DOWNLOAD_REP, and @c LOG_APPEND may go up to
 * @c MAX_DATA_PAYLOAD_SZ.
 * @param fd Connected socket.
 * @param out_msg_buffer Working buffer; at least @c HEADER_SIZE + @p str_size bytes.
 * @param payload Payload bytes.
 * @param str_size Payload size; must equal @c msg_header->pl_size.
 * @param msg_header Header with @c msg_type and @c pl_size; @c checksum is filled here.
 * @return @c NET_OK on success, @c NET_ERROR on invalid type/size or send error.
 */
int simple_send(int fd, uint8_t* out_msg_buffer, const uint8_t* payload, uint32_t str_size, pl_header* msg_header);

/**
 * @brief Receives a header followed by an arbitrary byte payload, validating the CRC.
 * @param fd Connected socket.
 * @param payload Payload destination; the caller allocates at least @p str_size bytes.
 * @param str_size Capacity of @p payload; a larger @c pl_size is rejected.
 * @return @c msg_t with @c status @c NET_OK, @c NET_ERROR (type/size/CRC), or @c NET_CLOSED.
 */
msg_t simple_recv(int fd, uint8_t* payload, uint32_t str_size);

/**
 * @brief Builds a reply header: echoes the TransactionID, swaps src/dst.
 * @param out Destination header; the caller allocates.
 * @param in Header of the received message.
 * @param self NodeID of the replier (becomes @c src_node).
 * @param msg_type Reply type (`ACK`, `ERROR`, …).
 * @param pl_size Payload size in bytes.
 */
void fill_reply_header(pl_header *out, const pl_header *in, const node_id_t *self, uint16_t msg_type,
                       uint32_t pl_size);

/**
 * @brief Sends an ACK echoing the TransactionID of @p req.
 * @param fd Connected socket.
 * @param req Header of the original message.
 * @param self NodeID of the replier.
 * @param ack Payload with the acknowledged NodeID.
 * @return @c NET_OK on success, @c NET_ERROR otherwise.
 */
int send_ack(int fd, const pl_header *req, const node_id_t *self, const ack_t *ack);

/**
 * @brief Sends an ERROR echoing the TransactionID of @p req.
 * @param fd Connected socket.
 * @param req Header of the original message.
 * @param self NodeID of the replier.
 * @param code `1` malformed, `2` members full, `3` unsupported, `4` invalid type, `6` metadata full.
 * @param reason UTF-8 text (up to 63 chars + NUL); may be NULL.
 * @return @c NET_OK on success, @c NET_ERROR otherwise.
 */
int send_error(int fd, const pl_header *req, const node_id_t *self, uint32_t code, const char *reason);

/**
 * @brief Sends a JOIN (originating message, not a reply).
 * @param fd Socket connected to the Super Peer.
 * @param self NodeID of the joiner (becomes @c src_node and @c join.node_id).
 * @param join Advertised IPv4/port and @c node_type.
 * @return @c NET_OK on success, @c NET_ERROR otherwise.
 */
int send_join(int fd, const node_id_t *self, const join_t *join);

/**
 * @brief Sends a LEAVE (originating message, not a reply).
 * @param fd Socket connected to the Super Peer.
 * @param self NodeID of the leaver (becomes @c src_node).
 * @param leave If @c node_id is zeroed, uses @p self.
 * @return @c NET_OK on success, @c NET_ERROR otherwise.
 */
int send_leave(int fd, const node_id_t *self, const leave_t *leave);

/** Chord node on the wire: NodeID (32) + IPv4 (4) + port (2), big-endian. */
#define CHORD_NODE_WIRE_SIZE 38u
/** @c CLOSEST_PRECEDING request: just the identifier being looked up. */
#define CHORD_CLOSEST_REQ_SIZE NODE_ID_SIZE
/** @c CLOSEST_PRECEDING reply: a status byte and a node. */
#define CHORD_CLOSEST_REP_SIZE (1u + CHORD_NODE_WIRE_SIZE)
/** The lookup still has a hop to go. */
#define CHORD_STEP_NEXT 0
/** The returned node is the successor of the identifier. */
#define CHORD_STEP_DONE 1
/** Maximum successors in @c GET_SUCCESSORS. Equal to @c CHORD_R. */
#define CHORD_SUCCESSORS_MAX 3u
/**
 * @brief Maximum hops in a @c FIND_SUCCESSOR reply.
 *
 * Fits in @c MAX_CONTROL_PAYLOAD_SZ together with the 2-byte count.
 */
#define CHORD_LOOKUP_PATH_MAX 64u

/**
 * @brief Chord node as payload, without the status or the count.
 */
typedef struct {
  uint8_t id[NODE_ID_SIZE]; /**< NodeID, 32 raw bytes. */
  uint32_t ipv4;            /**< IPv4, network byte order. */
  uint16_t port;            /**< TCP port, host byte order. On the wire it is big-endian. */
} chord_peer_t;

/**
 * @brief Writes a @c chord_peer_t as @c CHORD_NODE_WIRE_SIZE bytes.
 * @param in Source node.
 * @param out Destination; the caller allocates at least @c CHORD_NODE_WIRE_SIZE bytes.
 * @return 0 on success, -1 if any pointer is null.
 * @note The IPv4 is already in network byte order and is copied as is. The port
 *       is written in big-endian.
 */
int chord_peer_pack(const chord_peer_t *in, uint8_t *out);

/**
 * @brief Reads a node written by @c chord_peer_pack.
 * @param out Destination; the caller allocates.
 * @param in Wire bytes.
 * @return 0 on success, -1 if any pointer is null.
 */
int chord_peer_unpack(chord_peer_t *out, const uint8_t *in);

/**
 * @brief Packs the @c CLOSEST_PRECEDING reply.
 * @param done @c CHORD_STEP_DONE or @c CHORD_STEP_NEXT.
 * @param node Returned node. When the lookup is complete, it is the successor of the key.
 * @param out Destination; the caller allocates at least @c CHORD_CLOSEST_REP_SIZE bytes.
 * @param out_cap Capacity of @p out.
 * @return Bytes written, or -1 if the status or buffer is invalid.
 */
ssize_t chord_closest_reply_pack(uint8_t done, const chord_peer_t *node, uint8_t *out, size_t out_cap);

/**
 * @brief Reads the reply packed by @c chord_closest_reply_pack.
 * @param done Receives @c CHORD_STEP_DONE or @c CHORD_STEP_NEXT.
 * @param node Receives the node.
 * @param in Received payload.
 * @param in_len Size of @p in. Must be @c CHORD_CLOSEST_REP_SIZE.
 * @return 1 on success, 0 if the buffer or status is invalid.
 */
int chord_closest_reply_unpack(uint8_t *done, chord_peer_t *node, const uint8_t *in, size_t in_len);

/**
 * @brief Packs the @c GET_SUCCESSORS reply: count and the nodes.
 * @param nodes List. May be null if @p count is 0.
 * @param count Count, at most @c CHORD_SUCCESSORS_MAX.
 * @param out Destination; the caller allocates.
 * @param out_cap Capacity of @p out.
 * @return Bytes written, or -1 if the list or buffer is invalid.
 */
ssize_t chord_successors_pack(const chord_peer_t *nodes, unsigned count, uint8_t *out, size_t out_cap);

/**
 * @brief Reads the list packed by @c chord_successors_pack.
 * @param nodes Destination for the list; the caller allocates @p cap entries.
 * @param cap Capacity of @p nodes.
 * @param count Receives the number read.
 * @param in Received payload.
 * @param in_len Size of @p in.
 * @return 1 on success, 0 if the buffer or count is invalid.
 */
int chord_successors_unpack(chord_peer_t *nodes, unsigned cap, unsigned *count, const uint8_t *in,
                            size_t in_len);

/**
 * @brief Packs the @c FIND_SUCCESSOR path.
 *
 * The count is written in 2 big-endian bytes, followed by the nodes. The last one is the owner of the key.
 * @param nodes Path nodes; the first is whoever received the request. Null if @p count is 0.
 * @param count Count, at most @c CHORD_LOOKUP_PATH_MAX.
 * @param out Destination; the caller allocates.
 * @param out_cap Capacity of @p out.
 * @return Bytes written, or -1 if the list or buffer is invalid.
 */
ssize_t chord_lookup_path_pack(const chord_peer_t *nodes, unsigned count, uint8_t *out, size_t out_cap);

/**
 * @brief Reads the path packed by @c chord_lookup_path_pack.
 * @param nodes Destination; the caller allocates @p cap entries.
 * @param cap Capacity of @p nodes.
 * @param count Receives the number read.
 * @param in Received payload.
 * @param in_len Size of @p in.
 * @return 1 on success, 0 if the buffer or count is invalid.
 */
int chord_lookup_path_unpack(chord_peer_t *nodes, unsigned cap, unsigned *count, const uint8_t *in,
                             size_t in_len);

/**
 * @brief One membership row on the @c GOSSIP wire.
 *
 * @c ipv4 is in network byte order. @c port is host byte order in the struct
 * and big-endian on the wire. @c last_heartbeat is epoch in seconds, big-endian on the wire.
 * @c node_type follows @c node_type_t and @c state follows @c member_state_t.
 */
typedef struct {
  uint8_t id[NODE_ID_SIZE]; /**< NodeID. */
  uint32_t ipv4;            /**< Advertised IPv4, network byte order. */
  uint16_t port;            /**< TCP port, host byte order. */
  uint8_t node_type;        /**< @c PEER or @c SUPERPEER. */
  uint8_t state;            /**< @c MEMBER_ALIVE through @c MEMBER_REMOVED. */
  uint64_t last_heartbeat;  /**< Epoch of the last observed beat. */
  uint32_t version;         /**< How many times the row changed state. */
} gossip_member_t;

/** Bytes of a @c gossip_member_t on the wire. */
#define GOSSIP_ENTRY_WIRE_SIZE 52u

/**
 * @brief Maximum rows in a @c GOSSIP.
 *
 * 2 count bytes plus 64 entries fit in @c MAX_CONTROL_PAYLOAD_SZ.
 */
#define GOSSIP_MAX_ENTRIES 64u

/**
 * @brief Packs the @c GOSSIP membership.
 *
 * The count is written in 2 big-endian bytes, followed by the rows.
 * @param rows Rows. Null if @p count is 0.
 * @param count Count, at most @c GOSSIP_MAX_ENTRIES.
 * @param out Destination; the caller allocates.
 * @param out_cap Capacity of @p out.
 * @return Bytes written, or -1 if the list or buffer is invalid.
 */
ssize_t gossip_members_pack(const gossip_member_t *rows, unsigned count, uint8_t *out, size_t out_cap);

/**
 * @brief Reads the membership packed by @c gossip_members_pack.
 * @param rows Destination; the caller allocates @p cap rows.
 * @param cap Capacity of @p rows.
 * @param count Receives the number read.
 * @param in Received payload.
 * @param in_len Size of @p in.
 * @return 1 on success, 0 if the buffer, count, or a state is invalid.
 */
int gossip_members_unpack(gossip_member_t *rows, unsigned cap, unsigned *count, const uint8_t *in,
                          size_t in_len);

/**
 * @brief Sends a HEARTBEAT (originating message, not a reply), no payload.
 * @param fd Socket connected to the destination.
 * @param self NodeID of the beat emitter (becomes @c src_node).
 * @return @c NET_OK on success, @c NET_ERROR otherwise.
 */
int send_heartbeat(int fd, const node_id_t *self);

/**
 * @brief Starts a Bully election: sends ELECTION (originating message, no payload).
 * @param fd Socket connected to the higher-priority node.
 * @param self NodeID of the election starter (becomes @c src_node).
 * @return @c NET_OK on success, @c NET_ERROR otherwise.
 */
int send_election(int fd, const node_id_t *self);

/**
 * @brief Replies OK to an ELECTION, signaling that a higher node is alive. No payload.
 * @param fd Socket connected to the node that started the election.
 * @param self NodeID of the replier (becomes @c src_node).
 * @return @c NET_OK on success, @c NET_ERROR otherwise.
 */
int send_ok(int fd, const node_id_t *self);

/**
 * @brief Announces the newly elected coordinator: sends COORDINATOR (originating message), no payload.
 * @param fd Socket connected to one of the other Super Peers.
 * @param self NodeID of the elected coordinator (becomes @c src_node).
 * @return @c NET_OK on success, @c NET_ERROR otherwise.
 */
int send_coordinator(int fd, const node_id_t *self);

/**
 * @brief Fixed payload size of a control type.
 * @param t Value of @c message_type.
 * @return Payload bytes (0 for PING/PONG), or @c -1 if @p t is out of range.
 */
int32_t payload_size_for(uint16_t t);

/** Size of the ObjectID, in bytes. */
#define METADATA_OBJECT_ID_SIZE 32

/** Size of a chunk hash, in bytes. */
#define METADATA_CHUNK_HASH_SIZE 32

/** Logical name on the wire, including the NUL. At most 255 usable characters. */
#define METADATA_FILENAME_MAX 256

/**
 * @brief Ceiling of the serialized record, in bytes.
 *
 * Distinct from the control payload (4096). A metadata record fits
 * below a 4 MB chunk.
 */
#define METADATA_PAYLOAD_MAX (64u * 1024u)

/**
 * @brief Fixed prefix on the wire, in bytes.
 *
 * object_id (32) + filename (256) + size (8) + chunk_count (4) +
 * version (4) + owner (32) = 336. The tail is @c chunk_count hashes.
 */
#define METADATA_WIRE_PREFIX 336

/**
 * @brief Metadata of a file, on the wire and in the Super Peer table.
 *
 * Corresponds to the checkpoint's `FileMetadata`. The owner is the 32-byte
 * NodeID already used in the JOIN. The hashes form a contiguous block, not a
 * vector of pointers.
 */
typedef struct {
  uint8_t object_id[METADATA_OBJECT_ID_SIZE]; /**< ObjectID, 32 raw bytes. */
  char filename[METADATA_FILENAME_MAX];       /**< Logical name, NUL-terminated. */
  uint64_t size;                              /**< Size of the original file, in bytes. */
  uint32_t chunk_count;                       /**< Number of hashes in @c chunk_hashes. */
  uint32_t version;                           /**< Record version. */
  node_id_t owner;                            /**< NodeID of the publisher. */
  uint8_t *chunk_hashes;                      /**< @c chunk_count * 32 bytes, or NULL if zero.
                                                   SHA-256 of the original chunk, before LZ4. */
} file_metadata_t;

/**
 * @brief Tells whether the ObjectID is 32 zero bytes.
 * @param id 32-byte key.
 * @return 1 if all bytes are zero, 0 otherwise.
 */
int metadata_id_is_zero(const uint8_t id[METADATA_OBJECT_ID_SIZE]);

/**
 * @brief Tells whether the name fits in the field and is non-empty.
 * @param filename Name to validate. May be NULL.
 * @return 1 if there is at least one character and a NUL within @c METADATA_FILENAME_MAX, 0 otherwise.
 */
int metadata_name_ok(const char *filename);

/**
 * @brief Wire size of a record with @p chunk_count hashes.
 * @param chunk_count Number of chunks.
 * @return @c METADATA_WIRE_PREFIX + hashes, or 0 if it exceeds @c METADATA_PAYLOAD_MAX.
 */
size_t metadata_wire_size(uint32_t chunk_count);

/**
 * @brief Zeroes a record. Does not release @c chunk_hashes.
 * @param meta Destination; the caller allocates. NULL is ignored.
 */
void metadata_init(file_metadata_t *meta);

/**
 * @brief Releases the hash block and zeroes the record.
 * @param meta Record whose @c chunk_hashes memory belongs to the caller.
 */
void metadata_release(file_metadata_t *meta);

/**
 * @brief Serializes a record in big-endian, without pointers.
 *
 * A prefix of @c METADATA_WIRE_PREFIX bytes followed by the hashes in
 * chunk order. Each multibyte integer goes in network byte order.
 * @param meta Source record.
 * @param out Destination; the caller allocates.
 * @param out_cap Capacity of @p out, in bytes.
 * @return Bytes written, or -1 if the record or buffer is invalid.
 */
ssize_t metadata_pack(const file_metadata_t *meta, uint8_t *out, size_t out_cap);

/**
 * @brief Rebuilds a record from the @c metadata_pack layout.
 *
 * Allocates @c chunk_hashes when @c chunk_count is greater than zero. The caller
 * releases with @c metadata_release. A zeroed ObjectID, empty name, or tail that
 * does not match @c chunk_count fail without leaving memory pending.
 * @param out Destination; the caller allocates the struct.
 * @param in Payload bytes, without the message header.
 * @param in_len Size of @p in. Must equal the size computed from @c chunk_count.
 * @return 1 on success, 0 if the buffer, name, or tail is invalid.
 */
int metadata_unpack(file_metadata_t *out, const uint8_t *in, size_t in_len);

/**
 * @brief Serializes a LOOKUP: name in a fixed field of @c METADATA_FILENAME_MAX bytes.
 * @param filename Logical name, NUL-terminated.
 * @param out Destination; the caller allocates at least @c METADATA_FILENAME_MAX bytes.
 * @param out_cap Capacity of @p out.
 * @return Bytes written, or -1 if the name or buffer is invalid.
 */
ssize_t lookup_pack(const char *filename, uint8_t *out, size_t out_cap);

/**
 * @brief Reads the name of a LOOKUP packed by @c lookup_pack.
 * @param filename Destination, with room for @c METADATA_FILENAME_MAX bytes.
 * @param filename_cap Capacity of @p filename.
 * @param in Received payload.
 * @param in_len Size of @p in. Must be @c METADATA_FILENAME_MAX.
 * @return 1 on success, 0 if the buffer or name is invalid.
 */
int lookup_unpack(char *filename, size_t filename_cap, const uint8_t *in, size_t in_len);

/**
 * @brief Serializes a DOWNLOAD_REQ (object_id + index, big-endian).
 * @param object_id 32-byte ObjectID.
 * @param chunk_index Chunk index.
 * @param out Destination; the caller allocates at least @c DOWNLOAD_REQ_WIRE_SIZE bytes.
 * @param out_cap Capacity of @p out.
 * @return Bytes written, or -1 if the argument or buffer is invalid.
 */
ssize_t download_req_pack(const uint8_t object_id[METADATA_OBJECT_ID_SIZE], uint32_t chunk_index,
                          uint8_t *out, size_t out_cap);

/**
 * @brief Reads a DOWNLOAD_REQ packed by @c download_req_pack.
 * @param object_id Receives the ObjectID; the caller allocates 32 bytes.
 * @param chunk_index Receives the index.
 * @param in Received payload.
 * @param in_len Size of @p in. Must be @c DOWNLOAD_REQ_WIRE_SIZE.
 * @return 1 on success, 0 if the buffer is invalid or the ObjectID is zero.
 */
int download_req_unpack(uint8_t object_id[METADATA_OBJECT_ID_SIZE], uint32_t *chunk_index,
                        const uint8_t *in, size_t in_len);

/**
 * @brief Wire size of a DOWNLOAD_REP with @p comp_len LZ4 bytes.
 * @param comp_len Size of the compressed block.
 * @return @c CHUNK_WIRE_PREFIX + @p comp_len, or 0 if it exceeds @c MAX_DATA_PAYLOAD_SZ
 *         or if @p comp_len is 0.
 */
size_t download_rep_wire_size(uint32_t comp_len);

/**
 * @brief Serializes a DOWNLOAD_REP: big-endian prefix followed by the LZ4 bytes.
 * @param object_id 32-byte ObjectID.
 * @param chunk_index Chunk index.
 * @param original_len Size of the chunk before LZ4. At most @c CHUNK_PLAIN_MAX.
 * @param comp Compressed bytes.
 * @param comp_len Size of @p comp.
 * @param out Destination; the caller allocates.
 * @param out_cap Capacity of @p out.
 * @return Bytes written, or -1 if the record or buffer is invalid.
 */
ssize_t download_rep_pack(const uint8_t object_id[METADATA_OBJECT_ID_SIZE], uint32_t chunk_index,
                          uint32_t original_len, const uint8_t *comp, uint32_t comp_len,
                          uint8_t *out, size_t out_cap);

/**
 * @brief Reads a DOWNLOAD_REP. @p comp points into @p in (does not allocate).
 * @param object_id Receives the ObjectID.
 * @param chunk_index Receives the index.
 * @param original_len Receives the original size.
 * @param comp Receives the pointer to the LZ4 bytes inside @p in.
 * @param comp_len Receives the size of the compressed block.
 * @param in Received payload.
 * @param in_len Size of @p in. Must match @c comp_len.
 * @return 1 on success, 0 if the buffer, ObjectID, or sizes are invalid.
 */
int download_rep_unpack(uint8_t object_id[METADATA_OBJECT_ID_SIZE], uint32_t *chunk_index,
                        uint32_t *original_len, const uint8_t **comp, uint32_t *comp_len,
                        const uint8_t *in, size_t in_len);

/** TransactionID of an operation log entry, in bytes. Equal to @c trsc_id. */
#define SMR_TRSC_ID_SIZE 16

/** SHA-256 of the canonical command, in bytes. */
#define SMR_CHECKSUM_SIZE 32

/**
 * @brief Operation recorded in the log.
 *
 * The values are the operation byte on the wire. @c SMR_OP_PUT is the harness's
 * name/value pair; the other three are the state machine operations of the spec.
 */
typedef enum {
  SMR_OP_STORE = 1,  /**< Publication of @c file_metadata_t. */
  SMR_OP_DELETE = 2, /**< Logical removal by ObjectID. */
  SMR_OP_UPDATE = 3, /**< Replacement of an existing record. */
  SMR_OP_PUT = 4     /**< Harness name and value; the ObjectID is SHA-256(name || value). */
} smr_op_t;

/**
 * @brief An operation log entry, also the body of @c LOG_APPEND.
 *
 * @c timestamp is logical time and repeats @c log_index. @c version is the version
 * the hash table holds after the apply, the same as @c file_metadata_t.
 * @c stored applies to @c SMR_OP_STORE and @c SMR_OP_UPDATE; in the other
 * operations @c chunk_hashes is NULL. The log owns this block.
 */
typedef struct {
  uint64_t log_index;                         /**< Global sequence. The first entry is 1. */
  uint8_t transaction_id[SMR_TRSC_ID_SIZE];   /**< Operation identifier. */
  smr_op_t operation;                         /**< What the apply executes. */
  uint8_t object_id[METADATA_OBJECT_ID_SIZE]; /**< Record key. */
  uint64_t timestamp;                         /**< Logical time, equal to @c log_index. */
  uint32_t version;                           /**< Record version after the apply. */
  uint8_t checksum[SMR_CHECKSUM_SIZE];        /**< SHA-256 of the command with this field zeroed. */
  char name[METADATA_FILENAME_MAX];           /**< Logical name, NUL-terminated. */
  file_metadata_t stored;                     /**< Record to install on STORE/UPDATE. */
} smr_entry_t;

/**
 * @brief Fixed prefix of @c LOG_APPEND, before the optional metadata body.
 *
 * operation (1) + log_index (8) + transaction_id (16) + object_id (32) +
 * timestamp (8) + version (4) + checksum (32) + name (256) + stored_len (4).
 * Integers in big-endian. @c stored_len bytes of @c metadata_pack follow the
 * prefix in @c SMR_OP_STORE and @c SMR_OP_UPDATE; in the other operations the
 * size is 0.
 */
#define LOG_APPEND_PREFIX 361

/**
 * @brief Serializes a @c LOG_APPEND entry in big-endian, without pointers.
 *
 * The checksum goes on the wire as is. Whoever seals the entry zeroes this field before
 * computing the SHA-256 of the command.
 * @param entry Source entry.
 * @param out Destination; the caller allocates.
 * @param out_cap Capacity of @p out, in bytes.
 * @return Bytes written, or -1 if the entry or buffer is invalid.
 */
ssize_t log_append_pack(const smr_entry_t *entry, uint8_t *out, size_t out_cap);

/**
 * @brief Rebuilds an entry from the @c log_append_pack layout.
 *
 * Allocates @c stored.chunk_hashes when the operation carries hashes. The caller releases
 * with @c metadata_release on @c stored. A mismatched checksum fails without leaving
 * memory pending.
 * @param out Destination; the caller allocates the struct.
 * @param in Payload bytes, without the message header.
 * @param in_len Size of @p in.
 * @return 1 on success, 0 if the buffer, name, or checksum is invalid.
 */
int log_append_unpack(smr_entry_t *out, const uint8_t *in, size_t in_len);

/**
 * @brief Serializes the client @c PUT request.
 *
 * Big-endian layout: @c name_len (uint16), the name bytes without the NUL,
 * @c value_len (uint32), and the value bytes. The value does not enter the hash table;
 * the Super Peer uses it only for the ObjectID.
 * @param name Logical name, NUL-terminated.
 * @param value Value bytes. May be NULL if @p value_len is 0.
 * @param value_len Size of @p value.
 * @param out Destination; the caller allocates.
 * @param out_cap Capacity of @p out, in bytes.
 * @return Bytes written, or -1 if the name, value, or buffer is invalid.
 */
ssize_t put_request_pack(const char *name, const uint8_t *value, size_t value_len,
                         uint8_t *out, size_t out_cap);

/**
 * @brief Rebuilds name and value from a @c put_request_pack payload.
 *
 * @p value points into @p in. The caller does not release this pointer.
 * @param name Name destination, NUL-terminated; the caller allocates.
 * @param name_cap Capacity of @p name, in bytes, including the NUL.
 * @param value Receives the pointer to the value bytes inside @p in.
 * @param value_len Receives the size of the value.
 * @param in Received payload, without the header.
 * @param in_len Size of @p in. Must match the layout.
 * @return 1 on success, 0 if the buffer or name is invalid.
 */
int put_request_unpack(char *name, size_t name_cap, const uint8_t **value, size_t *value_len,
                       const uint8_t *in, size_t in_len);

#endif
