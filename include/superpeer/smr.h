#ifndef SMR_H
#define SMR_H

#include "superpeer/metadata.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @file smr.h
 * @brief Super Peer operation log and deterministic SMR application.
 *
 * An entry is a record. The coordinator sets @c log_index, @c version, and the
 * checksum, while the others install the same entry. The log lock lives in
 * @c superpeer_t and is not held during connect or send.
 */

/** Ceiling on in-memory log entries. It is not a wire limit. */
#define SMR_LOG_MAX 256

/** Connect deadline for 2PC and IST messages, in milliseconds. */
#define SMR_CONNECT_TIMEOUT_MS 2000
/** Deadline of each send and recv of the 2PC and IST: vote, decision ACK, SNAPSHOT, and STATE_TRANSFER. */
#define SMR_IO_TIMEOUT_MS 5000
/**
 * Deadline for whoever forwarded the proposal while waiting for the coordinator to close the round.
 * Must stay above the sum of the deadlines of a round and of the
 * @c BT_PAUSE_AFTER_PREPARE pause used in the demo.
 */
#define SMR_FORWARD_TIMEOUT_MS 120000
/** Coordinator silence, after the YES, before the participant asks for the outcome. */
#define SMR_DECISION_POLL_MS 5000
/** Wait before the IST that fixes a hole in the log. Lets an in-flight COMMIT arrive first. */
#define SMR_IST_RETRY_DELAY_MS 1000
/** Attempts, between waits, to close a PREPARED slot without a decision. */
#define SMR_SETTLE_TRIES 12

struct superpeer;

/**
 * @brief Local phase of a 2PC transaction.
 *
 * The slot occupies @c SMR_TX_PREPARED. @c SMR_TX_COMMITTED and @c SMR_TX_ABORTED
 * are decisions: the hash table changes only on the first.
 */
typedef enum {
  SMR_TX_NONE = 0,      /**< No transaction in the slot. */
  SMR_TX_PREPARED = 1,  /**< Entry stored, still outside the hash table. */
  SMR_TX_COMMITTED = 2, /**< Decision to apply, or COMMIT record. */
  SMR_TX_ABORTED = 3    /**< Decision to discard, or ABORT record. */
} smr_tx_phase_t;

/**
 * @brief IST offer: checkpoint mark and how many entries the requester lacks.
 *
 * The body is the entries with @c log_index greater than the requester's
 * @c last_applied. The wire format of @c SNAPSHOT and @c STATE_TRANSFER awaits
 * the contract with Student 1.
 */
typedef struct {
  uint64_t checkpoint_index;    /**< Mark already written in the source log. */
  uint64_t source_last_applied; /**< @c last_applied of the offerer. */
  size_t missing_count;         /**< Entries with index above the requester's. */
} smr_ist_offer_t;

/**
 * @brief Local log, in ascending @c log_index order.
 *
 * @c count is the number of sealed entries. @c last_applied is 0 while none
 * has been installed in the hash table; the next applicable entry is
 * @c last_applied + 1. A hole does not advance @c last_applied. The
 * @c prepared slot stays outside the table until @c smr_tx_finish with @c SMR_TX_COMMITTED.
 */
typedef struct {
  smr_entry_t entries[SMR_LOG_MAX]; /**< Entries in [0, count). The log owns @c stored.chunk_hashes. */
  size_t count;                     /**< Sealed entries. */
  uint64_t last_applied;            /**< Highest index already installed, or 0. */
  uint64_t checkpoint_index;        /**< Last index marked as a checkpoint, or 0. */
  smr_tx_phase_t prepared_phase;    /**< @c SMR_TX_PREPARED while the slot is occupied. */
  smr_entry_t prepared;             /**< Slot entry. The log owns @c stored.chunk_hashes. */
} smr_log_t;

/**
 * @brief Zeroes the log. Does not release hashes; the log must be empty.
 * @param log Destination; the caller allocates.
 */
void smr_log_init(smr_log_t *log);

/**
 * @brief Releases the hashes of each entry and of the PREPARED slot, and leaves the log empty.
 * @param log Log to empty. Null is ignored.
 */
void smr_log_shutdown(smr_log_t *log);

/**
 * @brief Writes the SHA-256 of the command into @c entry->checksum.
 *
 * The @c checksum field enters this computation zeroed. @c timestamp is already
 * the @c log_index. The wall clock is not used.
 * @param entry Entry already filled, with @c log_index and @c version sealed.
 * @return 1 on success, 0 if @p entry is null or the SHA-256 fails.
 */
int smr_entry_seal_checksum(smr_entry_t *entry);

/**
 * @brief Checks @c entry->checksum against the canonical command.
 * @param entry Received entry.
 * @return 1 if the checksum matches, 0 if @p entry is null or the digest differs.
 */
int smr_entry_checksum_ok(const smr_entry_t *entry);

/**
 * @brief Installs an entry into the hash table, in @c log_index order.
 *
 * An already-applied index is a no-op and returns success. An index greater than
 * @c last_applied + 1 does not write to the table. A mismatched checksum does not either.
 * @c SMR_OP_DELETE goes through @c metadata_table_delete. @c SMR_OP_STORE and
 * @c SMR_OP_UPDATE go through @c metadata_table_install.
 * @param log Log that records @c last_applied.
 * @param table Hash table of the same Super Peer. The caller serializes access.
 * @param entry Entry to apply. The log copies what it needs.
 * @return 1 if it applied or if the index was already applied, 0 on null
 *         argument, invalid checksum, hole, or full table.
 */
int smr_log_apply(smr_log_t *log, metadata_table_t *table, const smr_entry_t *entry);

/**
 * @brief Accepts or refuses an entry in the @c PREPARED slot, without writing to the table.
 *
 * The vote is YES when the checksum matches, @c log_index is @c last_applied + 1,
 * and the slot is free. Any other situation is NO and the slot does not change.
 * @param log Log that holds the slot.
 * @param entry Already-sealed entry. The log copies what it needs.
 * @return 1 if the entry stayed in the slot, 0 if the vote is NO or the argument is null.
 */
int smr_prepare_vote(smr_log_t *log, const smr_entry_t *entry);

/**
 * @brief Tells whether a NO vote on @c PREPARE came from a hole in the log.
 *
 * There is a hole when the entry's @c log_index exceeds @c last_applied + 1: this
 * node missed one or more COMMITs and only the IST brings it up to date. An
 * already-applied index, an occupied slot, and a bad checksum are not holes.
 * @param log Local log.
 * @param entry Entry of the @c PREPARE.
 * @return 1 if there is a hole, 0 otherwise or if any argument is null.
 */
int smr_vote_hole(const smr_log_t *log, const smr_entry_t *entry);

/**
 * @brief Closes the round from the votes.
 *
 * With no participant (@p n == 0) the decision is @c SMR_TX_COMMITTED: the
 * coordinator alone commits. A single NO is enough for @c SMR_TX_ABORTED.
 * @param yes 1 for YES and 0 for NO. May be null if @p n is 0.
 * @param n Number of remote votes.
 * @return @c SMR_TX_COMMITTED or @c SMR_TX_ABORTED.
 */
smr_tx_phase_t smr_tx_decide_votes(const int *yes, size_t n);

/**
 * @brief Decision when the coordinator disappears during @c PREPARE.
 *
 * If any survivor is in @c SMR_TX_COMMITTED, the outcome is COMMIT. With no
 * COMMIT, including an empty list, the decision is @c SMR_TX_ABORTED.
 * @param phases Phase seen at each survivor. Null counts as an empty list.
 * @param n Number of phases.
 * @return @c SMR_TX_COMMITTED or @c SMR_TX_ABORTED.
 */
smr_tx_phase_t smr_tx_decide_recover(const smr_tx_phase_t *phases, size_t n);

/**
 * @brief Applies the slot on COMMIT or discards it on ABORT.
 *
 * @c SMR_TX_COMMITTED goes through @c smr_log_apply. Repeating the same index does
 * not change @c version. An empty slot on COMMIT is success: there was nothing to apply.
 * @c SMR_TX_ABORTED releases the slot and does not write to the table.
 * @param log Log with the slot.
 * @param table Hash table of the same Super Peer.
 * @param decision @c SMR_TX_COMMITTED or @c SMR_TX_ABORTED.
 * @return 1 on success, 0 on null argument, unknown decision, or apply failure.
 */
int smr_tx_finish(smr_log_t *log, metadata_table_t *table, smr_tx_phase_t decision);

/**
 * @brief Lists the log entries strictly after @p requester_last.
 *
 * Does not include the @c PREPARED slot. @p missing receives pointers into
 * @p log, in @c log_index order, up to @p missing_cap. @c missing_count counts
 * all of them, even when the array does not fit.
 * @param log Log of the state offerer.
 * @param requester_last Last index the requester has already applied. 0 asks for the whole log.
 * @param offer Destination for the mark and the count. The caller allocates.
 * @param missing Destination for the pointers. May be null if only the count matters.
 * @param missing_cap Capacity of @p missing.
 * @return 1 on success, 0 if @p log or @p offer is null.
 */
int smr_ist_offer(const smr_log_t *log, uint64_t requester_last, smr_ist_offer_t *offer,
                  const smr_entry_t **missing, size_t missing_cap);

/**
 * @brief Seals a @c STORE in the local log or forwards it to the coordinator.
 *
 * With no known coordinator, applies to the local table. With a remote coordinator,
 * it only applies the entry that comes back in the @c LOG_APPEND. A local successor does
 * not open a socket to itself.
 * @param sp Super Peer that received the @c STORE.
 * @param meta Record published by the peer.
 * @return 1 if the local table ended up with the record, 0 if @p sp or @p meta
 *         is null or the replica fails.
 */
int smr_propose_store(struct superpeer *sp, const file_metadata_t *meta);

/**
 * @brief Seals a @c PUT name/value in the local log or forwards it to the coordinator.
 *
 * The ObjectID is SHA-256(name || value). The value does not become an entry field:
 * it only enters the ObjectID and checksum computation.
 * @param sp Super Peer that received the @c PUT. In the harness, port 5101.
 * @param name Logical name, NUL-terminated.
 * @param value Value bytes. May be empty only if @p value_len is 0.
 * @param value_len Size of @p value.
 * @return 1 if the local table ended up with the name, 0 on invalid argument or
 *         replica failure.
 */
int smr_propose_put(struct superpeer *sp, const char *name, const uint8_t *value, size_t value_len);

/**
 * @brief Notifies the log of who became the coordinator.
 *
 * The new leader pulls from whoever is ahead and reads the @c PREPARED slot of the live nodes.
 * If any has already applied the @c COMMIT, the others apply it too. If nobody
 * applied it, the round aborts. A follower asks the coordinator for a @c SNAPSHOT and
 * applies only what comes in @c STATE_TRANSFER.
 * @param sp Super Peer that received or won the @c COORDINATOR.
 * @param coordinator_id Announced NodeID. Null clears the known coordinator.
 * @param i_am_leader 1 if @p coordinator_id is this process.
 */
void smr_on_coordinator(struct superpeer *sp, const node_id_t *coordinator_id, int i_am_leader);

/**
 * @brief Handles a @c LOG_APPEND already read from the socket.
 *
 * Index 0 is a proposal: the coordinator seals, runs 2PC, and replies with another
 * @c LOG_APPEND on the same socket. Index from 1 is a replica: applies and
 * replies @c ACK. The caller does not hold the log lock.
 * @param sp Super Peer that received the message.
 * @param conn Connection socket. The reply goes out through it.
 * @param hdr Already-validated header.
 * @param payload Body bytes, without the header.
 * @param len Size of @p payload. Must match @c hdr->pl_size.
 * @return 1 if the entry was applied or the proposal was sealed, 0 if the
 *         payload was refused.
 */
int smr_ingest_append(struct superpeer *sp, int conn, const pl_header *hdr,
                      const uint8_t *payload, size_t len);

/**
 * @brief Votes on a @c PREPARE and, on the same socket, waits for @c COMMIT or @c ABORT.
 *
 * YES on the wire is @c ACK. NO is @c ERROR. The body is that of @c log_append_pack.
 * The hash table changes only if the following @c COMMIT closes the slot.
 * @param sp Participant.
 * @param conn Socket that already delivered the @c PREPARE. The decision is read here.
 * @param hdr Header of the @c PREPARE.
 * @param payload Body, without the header.
 * @param len Size of @p payload.
 * @return 1 if the vote was YES and the decision was applied, 0 if the vote was NO
 *         or the decision was refused.
 */
int smr_ingest_prepare(struct superpeer *sp, int conn, const pl_header *hdr,
                       const uint8_t *payload, size_t len);

/**
 * @brief Closes the slot with a @c COMMIT or @c ABORT arriving on another connection.
 *
 * Covers the coordinator going down in the @c PREPARE phase: the new leader sends the
 * decision on a new socket. The body is 24 bytes, @c transaction_id and
 * @c log_index. The slot closes only if both match the local @c PREPARED.
 * @param sp Participant.
 * @param conn Decision socket. The reply goes out through it.
 * @param hdr Already-validated header. The type is @c COMMIT or @c ABORT.
 * @param payload Body, without the header.
 * @param len Size of @p payload.
 * @return 1 if the slot closed, 0 if the decision does not match the slot.
 */
int smr_ingest_decision(struct superpeer *sp, int conn, const pl_header *hdr,
                        const uint8_t *payload, size_t len);

/**
 * @brief Answers a @c SNAPSHOT request and then sends the delta.
 *
 * The request is 9 bytes: kind 1 and `last_applied` in big-endian. The reply
 * is 46 bytes: kind 2, `checkpoint_index`, the source's `last_applied`,
 * `missing_count`, the slot phase (0 or 1), its `log_index`, and the
 * `transaction_id`. Each missing entry goes out as @c STATE_TRANSFER on the
 * same socket. `missing_count` 0 sends no @c STATE_TRANSFER.
 * @param sp Offerer of the log.
 * @param conn Request socket.
 * @param hdr Header of the @c SNAPSHOT.
 * @param payload Body of the request.
 * @param len Size of @p payload.
 * @return 1 if the reply went out, 0 if the request was refused.
 */
int smr_ingest_snapshot(struct superpeer *sp, int conn, const pl_header *hdr,
                        const uint8_t *payload, size_t len);

#endif
