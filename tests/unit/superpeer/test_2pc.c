#include "superpeer/smr.h"
#include "utils/test_utils.h"

#include <stdlib.h>
#include <string.h>

/**
 * @file test_2pc.c
 * @brief 2PC decision and PREPARED slot, without sockets.
 */

static void fill_id(uint8_t id[METADATA_OBJECT_ID_SIZE], uint8_t seed) {
  size_t i;

  for (i = 0; i < METADATA_OBJECT_ID_SIZE; i++) {
    id[i] = (uint8_t)(seed + i);
  }
}

static void set_name(char dst[METADATA_FILENAME_MAX], const char *src) {
  size_t n = strlen(src);

  memset(dst, 0, METADATA_FILENAME_MAX);
  if (n >= METADATA_FILENAME_MAX) {
    n = METADATA_FILENAME_MAX - 1;
  }
  memcpy(dst, src, n);
}

static file_metadata_t make_meta(uint8_t seed, const char *name, uint32_t version, uint32_t chunks) {
  file_metadata_t meta;
  size_t i;

  metadata_init(&meta);
  fill_id(meta.object_id, seed);
  set_name(meta.filename, name);
  meta.size = 1000u + seed;
  meta.chunk_count = chunks;
  meta.version = version;
  fill_id(meta.owner.bytes, (uint8_t)(seed + 3));
  if (chunks > 0) {
    meta.chunk_hashes = malloc((size_t)chunks * METADATA_CHUNK_HASH_SIZE);
    for (i = 0; i < (size_t)chunks * METADATA_CHUNK_HASH_SIZE; i++) {
      meta.chunk_hashes[i] = (uint8_t)(0x40 + seed + i);
    }
  }
  return meta;
}

static int seal_entry(smr_entry_t *entry, smr_op_t op, uint64_t index, uint32_t version,
                      const char *name, const uint8_t object_id[METADATA_OBJECT_ID_SIZE],
                      const file_metadata_t *meta) {
  memset(entry, 0, sizeof *entry);
  entry->operation = op;
  entry->log_index = index;
  entry->timestamp = index;
  entry->version = version;
  set_name(entry->name, name);
  memcpy(entry->object_id, object_id, METADATA_OBJECT_ID_SIZE);
  if (meta) {
    entry->stored = *meta;
    entry->stored.version = version;
  }
  return smr_entry_seal_checksum(entry);
}

static smr_log_t *new_log(void) {
  return calloc(1, sizeof(smr_log_t));
}

static metadata_table_t *new_table(void) {
  metadata_table_t *table = malloc(sizeof *table);

  if (table) {
    metadata_table_init(table);
  }
  return table;
}

/**
 * @brief All YES votes apply once. A second COMMIT does not bump version.
 */
static void test_all_yes_applies_once(void) {
  smr_log_t *log = new_log();
  metadata_table_t *table = new_table();
  file_metadata_t meta;
  smr_entry_t entry;
  const file_metadata_t *found;
  int votes[3] = {1, 1, 1};

  meta = make_meta(4, "a.pdf", 4, 1);
  expect(log != NULL && table != NULL, "allocates");
  expect(seal_entry(&entry, SMR_OP_STORE, 1, 4, "a.pdf", meta.object_id, &meta) == 1, "seals");
  expect(smr_prepare_vote(log, &entry) == 1, "local YES vote");
  expect(log->prepared_phase == SMR_TX_PREPARED && log->count == 0, "slot outside the table");
  expect(metadata_table_find_name(table, "a.pdf") == NULL, "prepare does not install");
  expect(smr_tx_decide_votes(votes, 3) == SMR_TX_COMMITTED, "all YES");
  expect(smr_tx_finish(log, table, SMR_TX_COMMITTED) == 1, "commit");
  found = metadata_table_find_name(table, "a.pdf");
  expect(found != NULL && found->version == 4, "sealed version");
  expect(found->chunk_hashes != NULL && found->chunk_hashes != meta.chunk_hashes, "table holds a copy");
  expect(log->count == 1 && log->last_applied == 1 && log->prepared_phase == SMR_TX_NONE, "slot cleared");
  expect(smr_tx_finish(log, table, SMR_TX_COMMITTED) == 1, "second commit without slot");
  expect(smr_log_apply(log, table, &entry) == 1, "replay of the same index");
  found = metadata_table_find_name(table, "a.pdf");
  expect(found != NULL && found->version == 4 && log->count == 1, "version unchanged");

  metadata_release(&meta);
  smr_log_shutdown(log);
  metadata_table_clear(table);
  free(log);
  free(table);
}

/**
 * @brief A NO clears the slot and does not write to the table.
 */
static void test_one_no_discards_slot(void) {
  smr_log_t *log = new_log();
  metadata_table_t *table = new_table();
  smr_entry_t entry;
  uint8_t id[METADATA_OBJECT_ID_SIZE];
  int votes[3] = {1, 0, 1};

  fill_id(id, 8);
  expect(seal_entry(&entry, SMR_OP_PUT, 1, 1, "fileB", id, NULL) == 1, "seals");
  expect(smr_prepare_vote(log, &entry) == 1, "slot occupied");
  expect(smr_tx_decide_votes(votes, 3) == SMR_TX_ABORTED, "one NO aborts");
  expect(smr_tx_finish(log, table, SMR_TX_ABORTED) == 1, "abort");
  expect(log->prepared_phase == SMR_TX_NONE && log->count == 0, "slot empty");
  expect(metadata_table_find_name(table, "fileB") == NULL, "table intact");
  expect(smr_tx_decide_votes(NULL, 0) == SMR_TX_COMMITTED, "no remote participant commits");
  expect(smr_tx_decide_votes(NULL, 2) == SMR_TX_ABORTED, "missing votes abort");
  expect(smr_tx_finish(NULL, table, SMR_TX_ABORTED) == 0, "null finish");
  expect(smr_tx_finish(log, table, SMR_TX_PREPARED) == 0, "unknown decision");

  smr_log_shutdown(log);
  metadata_table_clear(table);
  free(log);
  free(table);
}

/**
 * @brief Coordinator dead during PREPARE: without a COMMIT the round aborts.
 * With a COMMIT on any survivor, those still PREPARED apply.
 */
static void test_recover_from_prepare(void) {
  smr_log_t *behind = new_log();
  smr_log_t *ahead = new_log();
  metadata_table_t *table_behind = new_table();
  metadata_table_t *table_ahead = new_table();
  smr_entry_t entry;
  smr_tx_phase_t open_only[2] = {SMR_TX_PREPARED, SMR_TX_PREPARED};
  smr_tx_phase_t with_commit[2] = {SMR_TX_PREPARED, SMR_TX_COMMITTED};
  const file_metadata_t *found;
  uint8_t id[METADATA_OBJECT_ID_SIZE];

  fill_id(id, 3);
  expect(seal_entry(&entry, SMR_OP_PUT, 1, 2, "fileA", id, NULL) == 1, "seals");
  expect(smr_tx_decide_recover(open_only, 2) == SMR_TX_ABORTED, "nobody has COMMIT");
  expect(smr_tx_decide_recover(NULL, 0) == SMR_TX_ABORTED, "empty list aborts");
  expect(smr_prepare_vote(behind, &entry) == 1, "survivor voted YES");
  expect(smr_tx_finish(behind, table_behind, SMR_TX_ABORTED) == 1, "recovery abort");
  expect(metadata_table_find_name(table_behind, "fileA") == NULL, "interrupted upload disappears");
  expect(behind->count == 0, "abort does not advance the log");

  expect(smr_prepare_vote(behind, &entry) == 1, "back in the slot");
  expect(smr_log_apply(ahead, table_ahead, &entry) == 1, "another already committed");
  expect(smr_tx_decide_recover(with_commit, 2) == SMR_TX_COMMITTED, "one COMMIT settles it");
  expect(smr_tx_finish(behind, table_behind, SMR_TX_COMMITTED) == 1, "completes on the one that was behind");
  found = metadata_table_find_name(table_behind, "fileA");
  expect(found != NULL && found->version == 2, "COMMIT version");
  expect(smr_tx_finish(ahead, table_ahead, SMR_TX_COMMITTED) == 1, "one that already applied does not write again");
  found = metadata_table_find_name(table_ahead, "fileA");
  expect(found != NULL && found->version == 2 && ahead->count == 1, "version of the one ahead unchanged");

  smr_log_shutdown(behind);
  smr_log_shutdown(ahead);
  metadata_table_clear(table_behind);
  metadata_table_clear(table_ahead);
  free(behind);
  free(ahead);
  free(table_behind);
  free(table_ahead);
}

/**
 * @brief A NO from checksum, hole or occupied slot does not store the entry.
 */
static void test_vote_rejects(void) {
  smr_log_t *log = new_log();
  smr_entry_t entry;
  smr_entry_t other;
  uint8_t id[METADATA_OBJECT_ID_SIZE];

  fill_id(id, 9);
  expect(smr_prepare_vote(NULL, NULL) == 0, "null log");
  expect(seal_entry(&entry, SMR_OP_PUT, 1, 1, "ok", id, NULL) == 1, "seal 1");
  entry.checksum[0] ^= 0xff;
  expect(smr_prepare_vote(log, &entry) == 0, "bad checksum is NO");
  expect(log->prepared_phase == SMR_TX_NONE, "slot stays empty");
  entry.checksum[0] ^= 0xff;

  expect(seal_entry(&other, SMR_OP_PUT, 3, 1, "gap", id, NULL) == 1, "seal hole");
  expect(smr_prepare_vote(log, &other) == 0, "index with hole is NO");

  expect(smr_prepare_vote(log, &entry) == 1, "YES");
  expect(smr_prepare_vote(log, &entry) == 0, "second PREPARED is NO");
  expect(log->prepared.log_index == 1, "first slot remains");

  smr_log_shutdown(log);
  free(log);
}

/**
 * @brief Only an index above last_applied + 1 is a hole. That is what triggers IST.
 */
static void test_vote_hole_detection(void) {
  smr_log_t *log = new_log();
  metadata_table_t *table = new_table();
  smr_entry_t first;
  smr_entry_t next;
  smr_entry_t far;
  smr_entry_t stale;
  uint8_t id[METADATA_OBJECT_ID_SIZE];

  fill_id(id, 5);
  expect(smr_vote_hole(NULL, NULL) == 0, "null arguments are not a hole");
  expect(seal_entry(&first, SMR_OP_PUT, 1, 1, "one", id, NULL) == 1, "seal 1");
  expect(seal_entry(&next, SMR_OP_PUT, 2, 1, "two", id, NULL) == 1, "seal 2");
  expect(seal_entry(&far, SMR_OP_PUT, 5, 1, "five", id, NULL) == 1, "seal 5");
  expect(smr_vote_hole(log, &first) == 0, "next index is not a hole");
  expect(smr_vote_hole(log, &next) == 1, "empty log and index 2 is a hole");
  expect(smr_vote_hole(log, &far) == 1, "index 5 in an empty log is a hole");

  expect(smr_log_apply(log, table, &first) == 1, "apply 1");
  expect(smr_vote_hole(log, &next) == 0, "after applying 1, 2 is the next one");
  expect(smr_vote_hole(log, &far) == 1, "5 is still a hole");
  expect(seal_entry(&stale, SMR_OP_PUT, 1, 1, "one", id, NULL) == 1, "seal 1 again");
  expect(smr_vote_hole(log, &stale) == 0, "already applied index is not a hole");

  smr_log_shutdown(log);
  free(log);
  free(table);
}

int main(void) {
  test_vote_hole_detection();
  test_all_yes_applies_once();
  test_one_no_discards_slot();
  test_recover_from_prepare();
  test_vote_rejects();
  return test_report();
}
