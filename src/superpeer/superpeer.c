#include <arpa/inet.h>
#include <netinet/in.h>

#include "../../include/superpeer/superpeer.h"
#include "common/config.h"
#include "common/network.h"
#include "common/node.h"
#include "common/protocol.h"
#include "peer/storage.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <pthread.h>

void member_table_init(member_table_t *table) {
  if (!table) {
    return;
  }
  memset(table->entries, 0, sizeof table->entries);
  table->count = 0;
}

int member_table_update(member_table_t *table, const member_t *member) {
  size_t i;

  if (!table || !member) {
    return 0;
  }

  for (i = 0; i < table->count; i++) {
    if (table->entries[i].ipv4 == member->ipv4 && table->entries[i].port == member->port) {
      table->entries[i] = *member;
      return 1;
    }
  }

  if (table->count >= MEMBER_TABLE_MAX_SIZE) {
    return 0;
  }
  table->entries[table->count++] = *member;
  return 1;
}

int member_table_insert_new(member_table_t *table, const member_t *member) {
  size_t i;

  if (!table || !member) {
    return 0;
  }
  for (i = 0; i < table->count; i++) {
    if (table->entries[i].ipv4 == member->ipv4 && table->entries[i].port == member->port) {
      return 1;
    }
  }
  return member_table_update(table, member);
}

static int id_is_zero(const node_id_t *id) {
  node_id_t zero;

  memset(&zero, 0, sizeof zero);
  return node_id_cmp(id, &zero) == 0;
}

static member_t *member_slot_by_id(member_table_t *table, const node_id_t *id) {
  size_t i;

  for (i = 0; i < table->count; i++) {
    if (node_id_cmp(&table->entries[i].id, id) == 0) {
      return &table->entries[i];
    }
  }
  return NULL;
}

static void note_failed(node_id_t *ids, unsigned cap, unsigned *n, const node_id_t *id) {
  unsigned i;

  if (!ids || !n || *n >= cap) {
    return;
  }
  for (i = 0; i < *n; i++) {
    if (node_id_cmp(&ids[i], id) == 0) {
      return;
    }
  }
  ids[(*n)++] = *id;
}

static void member_from_gossip(member_t *dst, const gossip_member_t *src) {
  memset(dst, 0, sizeof *dst);
  memcpy(dst->id.bytes, src->id, NODE_ID_SIZE);
  dst->ipv4 = src->ipv4;
  dst->port = src->port;
  dst->node_type = (node_type_t)src->node_type;
  dst->state = (member_state_t)src->state;
  dst->last_heartbeat = (time_t)src->last_heartbeat;
  dst->version = src->version;
}

/* Inserts if the NodeID and address do not exist yet. Does not overwrite an old row. */
static int insert_gossip_row(member_table_t *table, const gossip_member_t *row) {
  member_t member;
  node_id_t id;

  memcpy(id.bytes, row->id, NODE_ID_SIZE);
  if (member_slot_by_id(table, &id) || member_table_find_addr(table, row->ipv4, row->port)) {
    return 1;
  }
  if (table->count >= MEMBER_TABLE_MAX_SIZE) {
    return 0;
  }
  member_from_gossip(&member, row);
  table->entries[table->count++] = member;
  return 1;
}

int member_apply_gossip(member_table_t *table, const node_id_t *self_id, const node_id_t *speaker,
                        const gossip_member_t *rows, unsigned count, node_id_t *failed_ids,
                        unsigned failed_cap, unsigned *failed_count) {
  unsigned i;
  unsigned noted = 0;

  if (!table || !self_id || (count > 0 && !rows) || (failed_cap > 0 && (!failed_ids || !failed_count))) {
    return 0;
  }
  if (failed_count) {
    *failed_count = 0;
  }

  for (i = 0; i < count; i++) {
    const gossip_member_t *row = &rows[i];
    node_id_t id;
    member_t *local;
    int speaker_row;

    if (row->node_type > SUPERPEER || row->state > MEMBER_REMOVED || row->port == 0) {
      continue;
    }
    memcpy(id.bytes, row->id, NODE_ID_SIZE);
    if (id_is_zero(&id) || node_id_cmp(&id, self_id) == 0) {
      continue;
    }
    speaker_row = speaker && node_id_cmp(&id, speaker) == 0;
    local = member_slot_by_id(table, &id);

    if (speaker_row) {
      if (!local) {
        gossip_member_t alive = *row;
        alive.state = MEMBER_ALIVE;
        alive.last_heartbeat = (uint64_t)time(NULL);
        insert_gossip_row(table, &alive);
      } else {
        local->ipv4 = row->ipv4;
        local->port = row->port;
        local->node_type = (node_type_t)row->node_type;
        local->state = MEMBER_ALIVE;
        local->last_heartbeat = time(NULL);
      }
      continue;
    }

    if (!local) {
      insert_gossip_row(table, row);
      local = member_slot_by_id(table, &id);
      if (local && local->node_type == SUPERPEER && local->state == MEMBER_FAILED) {
        note_failed(failed_ids, failed_cap, &noted, &id);
      }
      continue;
    }

    if (row->state == MEMBER_REMOVED && local->state != MEMBER_REMOVED) {
      local->state = MEMBER_REMOVED;
      local->version++;
      continue;
    }
    if (local->state == MEMBER_REMOVED) {
      continue;
    }

    if (local->node_type == SUPERPEER && row->node_type == SUPERPEER &&
        local->state == MEMBER_SUSPECT &&
        (row->state == MEMBER_SUSPECT || row->state == MEMBER_FAILED)) {
      local->state = MEMBER_FAILED;
      local->version++;
      note_failed(failed_ids, failed_cap, &noted, &id);
      continue;
    }

    if (row->last_heartbeat > (uint64_t)local->last_heartbeat) {
      member_state_t previous = local->state;
      member_from_gossip(local, row);
      if (previous != MEMBER_FAILED && local->node_type == SUPERPEER && local->state == MEMBER_FAILED) {
        note_failed(failed_ids, failed_cap, &noted, &id);
      }
      continue;
    }

    if (row->last_heartbeat == (uint64_t)local->last_heartbeat && row->state > local->state) {
      member_state_t previous = local->state;
      local->state = (member_state_t)row->state;
      local->version = row->version;
      if (previous != MEMBER_FAILED && local->node_type == SUPERPEER && local->state == MEMBER_FAILED) {
        note_failed(failed_ids, failed_cap, &noted, &id);
      }
    }
  }

  if (failed_count) {
    *failed_count = noted;
  }
  return 1;
}

/* Copies the table to the wire. The node's own row goes out ALIVE, with the current clock. */
static unsigned gossip_snapshot(const member_table_t *table, const node_id_t *self_id,
                                gossip_member_t *out, unsigned cap) {
  size_t i;
  unsigned n = 0;

  if (!table || !self_id || !out || cap == 0) {
    return 0;
  }
  for (i = 0; i < table->count && n < cap; i++) {
    const member_t *member = &table->entries[i];
    gossip_member_t *row = &out[n];

    if (member->port == 0 || id_is_zero(&member->id)) {
      continue;
    }
    memset(row, 0, sizeof *row);
    memcpy(row->id, member->id.bytes, NODE_ID_SIZE);
    row->ipv4 = member->ipv4;
    row->port = member->port;
    row->node_type = (uint8_t)member->node_type;
    row->state = (uint8_t)member->state;
    row->last_heartbeat = (uint64_t)member->last_heartbeat;
    row->version = member->version;
    if (node_id_cmp(&member->id, self_id) == 0) {
      row->state = MEMBER_ALIVE;
      row->last_heartbeat = (uint64_t)time(NULL);
    }
    n++;
  }
  return n;
}

static void gossip_log_failed(const member_table_t *table, const node_id_t *ids, unsigned count) {
  unsigned i;
  char ip[INET_ADDRSTRLEN];
  char hex[NODE_ID_HEX_SIZE];

  for (i = 0; i < count; i++) {
    const member_t *member = member_table_find_id(table, &ids[i]);

    if (!member || member->state != MEMBER_FAILED) {
      continue;
    }
    if (!inet_ntop(AF_INET, &member->ipv4, ip, sizeof ip)) {
      continue;
    }
    node_id_to_hex(&member->id, hex, sizeof hex);
    printf("FAILED %s %s:%u\n", hex, ip, (unsigned)member->port);
    fflush(stdout);
  }
}

const member_t *member_table_find_id(const member_table_t *table, const node_id_t *node_id) {
  size_t i;

  if (!table || !node_id) {
    return NULL;
  }
  for (i = 0; i < table->count; i++) {
    if (node_id_cmp(&table->entries[i].id, node_id) == 0) {
      return &table->entries[i];
    }
  }
  return NULL;
}

const member_t *member_table_find_addr(const member_table_t *table, uint32_t ipv4, uint16_t port) {
  size_t i;

  if (!table) {
    return NULL;
  }
  for (i = 0; i < table->count; i++) {
    if (table->entries[i].ipv4 == ipv4 && table->entries[i].port == port) {
      return &table->entries[i];
    }
  }
  return NULL;
}

void member_table_print(const member_table_t *table) {
  size_t i;
  static const char *const states[] = {"ALIVE", "SUSPECT", "FAILED", "REMOVED"};

  if (!table) {
    return;
  }

  for (i = 0; i < table->count; i++) {
    const member_t *m = &table->entries[i];
    char ip[INET_ADDRSTRLEN];
    char hex[NODE_ID_HEX_SIZE];
    const char *type = m->node_type == SUPERPEER ? "SUPERPEER" : "PEER";
    const char *state = ((size_t)m->state < 4) ? states[m->state] : "?";

    if (!inet_ntop(AF_INET, &m->ipv4, ip, sizeof ip) || !node_id_to_hex(&m->id, hex, sizeof hex)) {
      continue;
    }
    printf("%s %s %u %s %s\n", type, ip, (unsigned)m->port, hex, state);
  }
}

/* C6 contract: the record of an ObjectID changed (COMMIT or IST); the cache drops it.
   Prints nothing: runs right after the apply, between the 2PC lines. */
static void superpeer_lfu_invalidate(struct superpeer *sp,
                                     const uint8_t object_id[METADATA_OBJECT_ID_SIZE]) {
  if (sp) {
    lfu_invalidate_object(&sp->metadata_cache, object_id);
  }
}

int superpeer_init(superpeer_t *sp, const char *conf_path, uint16_t port, const char *name) {
  node_config_t cfg;
  member_t self;
  char ip[INET_ADDRSTRLEN];
  char hex[NODE_ID_HEX_SIZE];
  char roster_name[SUPERPEER_NAME_MAX];
  int fd;

  if (!sp || !conf_path) {
    return 0;
  }

  memset(sp, 0, sizeof *sp);
  sp->listend_fd = -1;
  roster_name[0] = '\0';

  if (!node_config_load(conf_path, &cfg) &&
      (port == 0 || !node_roster_load(conf_path, port, &cfg, roster_name, sizeof roster_name))) {
    fprintf(stderr, "superpeer_init: failed to load %s\n", conf_path);
    return 0;
  }
  if (cfg.node_type != SUPERPEER) {
    fprintf(stderr, "superpeer_init: type must be superpeer\n");
    return 0;
  }
  /* Roster (CP4): the `priority` column decides the Bully election. Without a roster
     (C1/C2), the table stays empty and the election falls back to the NodeID. */
  if (roster_name[0] &&
      !node_roster_priorities(conf_path, sp->roster, CONFIG_ROSTER_MAX, &sp->roster_count)) {
    sp->roster_count = 0;
  }

  if (port != 0) {
    cfg.port = port;
  }
  if (name && name[0]) {
    strncpy(sp->name, name, sizeof sp->name - 1);
  } else if (roster_name[0]) {
    strncpy(sp->name, roster_name, sizeof sp->name - 1);
  } else {
    strncpy(sp->name, "superpeer", sizeof sp->name - 1);
  }

  sp->cfg = cfg;

  /* Each Super Peer stores its own chunks (CP5). With a single folder, every
     process on the same machine would read each other's chunks and replication
     would not be observable. storage_put_chunk creates only the last level. */
  snprintf(sp->storage_root, sizeof sp->storage_root, "data/storage/%u", (unsigned)cfg.port);
  mkdir("data", 0777);
  mkdir("data/storage", 0777);

  if (!node_id_from_endpoint(cfg.ipv4, cfg.port, &sp->self_id)) {
    fprintf(stderr, "superpeer_init: failed to generate NodeID\n");
    return 0;
  }

  if (!inet_ntop(AF_INET, &cfg.ipv4, ip, sizeof ip) ||
      !node_id_to_hex(&sp->self_id, hex, sizeof hex)) {
    return 0;
  }
  printf("Node %s started\n", sp->name);
  printf("NodeID: %s\n", hex);
  fflush(stdout);

  member_table_init(&sp->members);
  metadata_table_init(&sp->metadata);
  self.id = sp->self_id;
  self.ipv4 = cfg.ipv4;
  self.port = cfg.port;
  self.node_type = SUPERPEER;
  self.state = MEMBER_ALIVE;
  self.last_heartbeat = (time_t)time(NULL);
  self.version = 0;
  if (!member_table_update(&sp->members, &self)) {
    fprintf(stderr, "superpeer_init: failed to self insert superpeer\n");
    return 0;
  }

  /* Coordination state (CP4): starts with no known coordinator, as FOLLOWER.
     The Bully election at boot decides the initial leader. */
  memset(&sp->coordinator_id, 0, sizeof sp->coordinator_id);
  sp->has_coordinator = 0;
  sp->coord_role = COORD_FOLLOWER;
  sp->election_needed = 0;

  if (pthread_mutex_init(&sp->members_lock, NULL) != 0) {
    fprintf(stderr, "superpeer_init: failed to init mutex\n");
    return 0;
  }
  if (pthread_mutex_init(&sp->metadata_lock, NULL) != 0) {
    fprintf(stderr, "superpeer_init: failed to init metadata mutex\n");
    pthread_mutex_destroy(&sp->members_lock);
    return 0;
  }
  if (pthread_mutex_init(&sp->coord_lock, NULL) != 0) {
    fprintf(stderr, "superpeer_init: failed to init coord mutex\n");
    pthread_mutex_destroy(&sp->metadata_lock);
    pthread_mutex_destroy(&sp->members_lock);
    return 0;
  }
  smr_log_init(&sp->smr);
  if (pthread_mutex_init(&sp->smr_lock, NULL) != 0) {
    fprintf(stderr, "superpeer_init: failed to init smr mutex\n");
    smr_log_shutdown(&sp->smr);
    pthread_mutex_destroy(&sp->coord_lock);
    pthread_mutex_destroy(&sp->metadata_lock);
    pthread_mutex_destroy(&sp->members_lock);
    return 0;
  }
  if (!chord_init(&sp->chord)) {
    fprintf(stderr, "superpeer_init: failed to init chord\n");
    pthread_mutex_destroy(&sp->smr_lock);
    smr_log_shutdown(&sp->smr);
    pthread_mutex_destroy(&sp->coord_lock);
    pthread_mutex_destroy(&sp->metadata_lock);
    pthread_mutex_destroy(&sp->members_lock);
    return 0;
  }
  if (!chord_create(&sp->chord, &sp->self_id, cfg.ipv4, cfg.port)) {
    fprintf(stderr, "superpeer_init: failed to create chord ring\n");
    chord_shutdown(&sp->chord);
    pthread_mutex_destroy(&sp->smr_lock);
    smr_log_shutdown(&sp->smr);
    pthread_mutex_destroy(&sp->coord_lock);
    pthread_mutex_destroy(&sp->metadata_lock);
    pthread_mutex_destroy(&sp->members_lock);
    return 0;
  }
  if (!lfu_init(&sp->metadata_cache, LFU_METADATA_CAP)) {
    fprintf(stderr, "superpeer_init: failed to init LFU cache\n");
    chord_shutdown(&sp->chord);
    pthread_mutex_destroy(&sp->smr_lock);
    smr_log_shutdown(&sp->smr);
    pthread_mutex_destroy(&sp->coord_lock);
    pthread_mutex_destroy(&sp->metadata_lock);
    pthread_mutex_destroy(&sp->members_lock);
    return 0;
  }
  sp->lfu_invalidate = superpeer_lfu_invalidate;
  fd = net_listen(cfg.port);
  if (fd < 0) {
    lfu_destroy(&sp->metadata_cache);
    chord_shutdown(&sp->chord);
    pthread_mutex_destroy(&sp->smr_lock);
    smr_log_shutdown(&sp->smr);
    pthread_mutex_destroy(&sp->coord_lock);
    pthread_mutex_destroy(&sp->metadata_lock);
    pthread_mutex_destroy(&sp->members_lock);
    return 0;
  }
  sp->listend_fd = fd;
  return 1;
}

static void fill_join_error(error_t *err, uint32_t code, const char *reason) {
  memset(err, 0, sizeof *err);
  err->code = code;
  if (reason) {
    strncpy((char *)err->reason, reason, sizeof err->reason - 1);
  }
}

int superpeer_handle_join(superpeer_t *sp, const pl_header *hdr, const join_t *join, ack_t *ack, error_t *err) {
  node_id_t jid;
  member_t member;
  const member_t *existing;
  uint8_t zero_id[NODE_ID_SIZE];

  if (!sp || !hdr || !join || !ack || !err) {
    if (err) {
      fill_join_error(err, 1, "null argument");
    }
    return 0;
  }

  memset(ack, 0, sizeof *ack);
  memset(err, 0, sizeof *err);
  memset(zero_id, 0, sizeof zero_id);
  memcpy(jid.bytes, join->node_id, NODE_ID_SIZE);

  if (hdr->msg_type != JOIN) {
    fill_join_error(err, 3, "unsupported message type");
    return 0;
  }
  if (memcmp(join->node_id, hdr->src_node, NODE_ID_SIZE) != 0 ||
      memcmp(join->node_id, zero_id, NODE_ID_SIZE) == 0) {
    fill_join_error(err, 1, "malformed JOIN payload");
    return 0;
  }
  if (join->node_type != PEER && join->node_type != SUPERPEER) {
    fill_join_error(err, 4, "invalid node_type");
    return 0;
  }
  if (join->port == 0 || join->ipv4 == 0) {
    fill_join_error(err, 1, "malformed JOIN payload");
    return 0;
  }

  existing = member_table_find_addr(&sp->members, join->ipv4, join->port);
  member.id = jid;
  member.ipv4 = join->ipv4;
  member.port = join->port;
  member.node_type = join->node_type == SUPERPEER ? SUPERPEER : PEER;
  member.state = MEMBER_ALIVE;
  member.last_heartbeat = (time_t)time(NULL);
  if (existing) {
    member.version = existing->version + 1;
  } else {
    member.version = 0;
  }

  if (!member_table_update(&sp->members, &member)) {
    fill_join_error(err, 2, "member table full");
    return 0;
  }

  memcpy(ack->node_id, jid.bytes, NODE_ID_SIZE);
  return 1;
}

/* CP2 verification output: File, Size, ObjectID, Chunks, Chunk i. */
static void metadata_record_print(const file_metadata_t *meta) {
  node_id_t id;
  char hex[NODE_ID_HEX_SIZE];
  uint32_t i;

  if (!meta) {
    return;
  }
  memcpy(id.bytes, meta->object_id, NODE_ID_SIZE);
  if (!node_id_to_hex(&id, hex, sizeof hex)) {
    return;
  }
  printf("File: %s\n", meta->filename);
  printf("Size: %llu bytes\n", (unsigned long long)meta->size);
  printf("ObjectID: %s\n", hex);
  printf("Chunks: %u\n", meta->chunk_count);
  for (i = 0; i < meta->chunk_count; i++) {
    memcpy(id.bytes, meta->chunk_hashes + (size_t)i * METADATA_CHUNK_HASH_SIZE, NODE_ID_SIZE);
    if (!node_id_to_hex(&id, hex, sizeof hex)) {
      continue;
    }
    printf("Chunk %u: %s\n", i, hex);
  }
  fflush(stdout);
}

int superpeer_handle_store(superpeer_t *sp, const pl_header *hdr, const uint8_t *payload,
                           size_t payload_len, ack_t *ack, error_t *err) {
  file_metadata_t meta;

  if (!sp || !hdr || !payload || !ack || !err) {
    if (err) {
      fill_join_error(err, 1, "null argument");
    }
    return 0;
  }

  memset(ack, 0, sizeof *ack);
  memset(err, 0, sizeof *err);

  if (hdr->msg_type != STORE) {
    fill_join_error(err, 3, "unsupported message type");
    return 0;
  }

  metadata_init(&meta);
  if (!metadata_unpack(&meta, payload, payload_len)) {
    fill_join_error(err, 1, "malformed STORE payload");
    return 0;
  }
  if (metadata_id_is_zero(meta.owner.bytes) ||
      memcmp(meta.owner.bytes, hdr->src_node, NODE_ID_SIZE) != 0) {
    metadata_release(&meta);
    fill_join_error(err, 1, "malformed STORE payload");
    return 0;
  }

  if (!smr_propose_store(sp, &meta)) {
    int full;

    pthread_mutex_lock(&sp->metadata_lock);
    full = metadata_table_find_id(&sp->metadata, meta.object_id) == NULL &&
           sp->metadata.count >= METADATA_TABLE_MAX;
    pthread_mutex_unlock(&sp->metadata_lock);
    metadata_release(&meta);
    if (full) {
      fill_join_error(err, 6, "metadata table full");
    } else {
      fill_join_error(err, 1, "replication failed");
    }
    return 0;
  }

  pthread_mutex_lock(&sp->metadata_lock);
  {
    const file_metadata_t *stored = metadata_table_find_id(&sp->metadata, meta.object_id);
    if (stored) {
      metadata_record_print(stored);
    }
  }
  pthread_mutex_unlock(&sp->metadata_lock);
  metadata_release(&meta);
  memcpy(ack->node_id, hdr->src_node, NODE_ID_SIZE);
  return 1;
}

int superpeer_handle_leave(superpeer_t *sp, const pl_header *hdr, const leave_t *leave, ack_t *ack) {
  node_id_t nid;
  size_t i;

  if (!sp || !hdr || !leave || !ack) {
    return 0;
  }
  (void)hdr;

  memset(ack, 0, sizeof *ack);
  memcpy(nid.bytes, leave->node_id, NODE_ID_SIZE);
  memcpy(ack->node_id, leave->node_id, NODE_ID_SIZE);

  for (i = 0; i < sp->members.count; i++) {
    if (node_id_cmp(&sp->members.entries[i].id, &nid) == 0) {
      sp->members.entries[i].state = MEMBER_REMOVED;
      break;
    }
  }
  return 1;
}

static int send_pong(int fd, const pl_header *req, const node_id_t *self) {
  uint8_t buf[HEADER_SIZE];
  pl_header hdr;

  if (!req || !self) {
    return NET_ERROR;
  }
  fill_reply_header(&hdr, req, self, PONG, 0);
  return send_message(fd, buf, sizeof buf, NULL, &hdr);
}

static void sleep_ms(unsigned ms) {
  struct timespec ts;

  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (long)(ms % 1000) * 1000000L;
  nanosleep(&ts, NULL);
}

/** Chunks live in the process storage; the peer only keeps the metadata in the table. */

typedef struct {
  superpeer_t *sp;
  int conn;
  struct sockaddr_in peer_addr;
} conn_job_t;

/* Original size of chunk `index`, derived from the file size. */
static uint32_t chunk_plain_len(const file_metadata_t *meta, uint32_t index) {
  uint64_t off;
  uint64_t remain;

  if (!meta || (uint64_t)index * CHUNK_PLAIN_MAX >= meta->size)
    return 0;
  off = (uint64_t)index * CHUNK_PLAIN_MAX;
  remain = meta->size - off;
  if (remain > CHUNK_PLAIN_MAX)
    remain = CHUNK_PLAIN_MAX;
  return (uint32_t)remain;
}

/* Sends a raw payload (STORE or DOWNLOAD_REP) as the reply. */
static int send_raw(int fd, const pl_header *req, const node_id_t *self, uint16_t type,
                    const uint8_t *payload, uint32_t len) {
  uint8_t *buf;
  pl_header hdr;
  int rc;

  buf = malloc((size_t)HEADER_SIZE + (size_t)len);
  if (!buf)
    return NET_ERROR;
  fill_reply_header(&hdr, req, self, type, len);
  rc = simple_send(fd, buf, payload, len, &hdr);
  free(buf);
  return rc;
}

/* LOOKUP: name -> STORE with the metadata, or an error. The caller holds metadata_lock. */
static int superpeer_handle_lookup(superpeer_t *sp, const uint8_t *payload, size_t payload_len,
                                   uint8_t *out, size_t out_cap, size_t *out_len, error_t *err) {
  char name[METADATA_FILENAME_MAX];
  const file_metadata_t *found;
  ssize_t n;
  uint64_t freq = 0;
  int evicted = 0;

  if (!sp || !payload || !out || !out_len || !err) {
    if (err)
      fill_join_error(err, 1, "null argument");
    return 0;
  }
  if (!lookup_unpack(name, sizeof name, payload, payload_len)) {
    fill_join_error(err, 1, "malformed LOOKUP payload");
    return 0;
  }
  /* Metadata Cache (CP5): a hit answers with the cached record, without reading the hash table. */
  if (lfu_get(&sp->metadata_cache, name, out, out_cap, out_len, &freq) == 1) {
    printf("cache hit\nLFU frequency %llu\n", (unsigned long long)freq);
    fflush(stdout);
    return 1;
  }
  printf("cache miss\n");
  fflush(stdout);
  found = metadata_table_find_name(&sp->metadata, name);
  if (!found) {
    fill_join_error(err, 1, "not found");
    return 0;
  }
  n = metadata_pack(found, out, out_cap);
  if (n < 0) {
    fill_join_error(err, 1, "malformed STORE payload");
    return 0;
  }
  *out_len = (size_t)n;
  if (lfu_put(&sp->metadata_cache, name, found->object_id, out, (size_t)n, &evicted)) {
    if (evicted) {
      printf("eviction\n");
    }
    printf("LFU frequency 1\n");
    fflush(stdout);
  }
  return 1;
}

/* Incoming DOWNLOAD_REP: stores the LZ4 block and replies ACK. */
static int superpeer_handle_chunk_put(superpeer_t *sp, const pl_header *hdr, const uint8_t *payload,
                                      size_t payload_len, ack_t *ack, error_t *err) {
  uint8_t object_id[METADATA_OBJECT_ID_SIZE];
  uint32_t index = 0;
  uint32_t original_len = 0;
  uint32_t comp_len = 0;
  const uint8_t *comp = NULL;
  const file_metadata_t *meta;

  if (!sp || !hdr || !payload || !ack || !err) {
    if (err)
      fill_join_error(err, 1, "null argument");
    return 0;
  }
  memset(ack, 0, sizeof *ack);
  if (!download_rep_unpack(object_id, &index, &original_len, &comp, &comp_len, payload, payload_len)) {
    fill_join_error(err, 1, "malformed DOWNLOAD_REP payload");
    return 0;
  }
  meta = metadata_table_find_id(&sp->metadata, object_id);
  if (!meta || index >= meta->chunk_count || original_len != chunk_plain_len(meta, index)) {
    fill_join_error(err, 1, "not found");
    return 0;
  }
  if (!storage_put_chunk(sp->storage_root, object_id, index, comp, comp_len)) {
    fill_join_error(err, 1, "storage write failed");
    return 0;
  }
  memcpy(ack->node_id, hdr->src_node, NODE_ID_SIZE);
  return 1;
}

/* DOWNLOAD_REQ: returns the stored block, still compressed. */
static int superpeer_handle_chunk_get(superpeer_t *sp, const uint8_t *payload, size_t payload_len,
                                      uint8_t *out, size_t out_cap, size_t *out_len, error_t *err) {
  uint8_t object_id[METADATA_OBJECT_ID_SIZE];
  uint32_t index = 0;
  uint32_t plain;
  const file_metadata_t *meta;
  long stored;
  uint8_t *comp = NULL;
  size_t comp_len = 0;
  ssize_t n;
  int ok = 0;

  if (!sp || !payload || !out || !out_len || !err) {
    if (err)
      fill_join_error(err, 1, "null argument");
    return 0;
  }
  if (!download_req_unpack(object_id, &index, payload, payload_len)) {
    fill_join_error(err, 1, "malformed DOWNLOAD_REQ payload");
    return 0;
  }
  meta = metadata_table_find_id(&sp->metadata, object_id);
  plain = meta ? chunk_plain_len(meta, index) : 0;
  if (!meta || index >= meta->chunk_count || plain == 0) {
    fill_join_error(err, 1, "not found");
    return 0;
  }
  stored = storage_chunk_size(sp->storage_root, object_id, index);
  if (stored <= 0) {
    fill_join_error(err, 1, "chunk missing");
    return 0;
  }
  comp = malloc((size_t)stored);
  if (!comp) {
    fill_join_error(err, 1, "out of memory");
    return 0;
  }
  if (!storage_get_chunk(sp->storage_root, object_id, index, comp, (size_t)stored, &comp_len) ||
      comp_len != (size_t)stored || comp_len > UINT32_MAX) {
    fill_join_error(err, 1, "chunk missing");
    goto done;
  }
  n = download_rep_pack(object_id, index, plain, comp, (uint32_t)comp_len, out, out_cap);
  if (n < 0) {
    fill_join_error(err, 1, "malformed DOWNLOAD_REP payload");
    goto done;
  }
  *out_len = (size_t)n;
  ok = 1;
done:
  free(comp);
  return ok;
}

typedef union {
  join_t join;
  leave_t leave;
  ack_t ack;
  error_t error;
  chord_peer_t notify;
} control_payload_t;

static void peer_from_node(chord_peer_t *dst, const chord_node_t *src) {
  memset(dst, 0, sizeof *dst);
  memcpy(dst->id, src->id.bytes, NODE_ID_SIZE);
  dst->ipv4 = src->ipv4;
  dst->port = src->port;
}

static chord_node_t node_from_peer(const chord_peer_t *src) {
  chord_node_t node;

  memset(&node, 0, sizeof node);
  memcpy(node.id.bytes, src->id, NODE_ID_SIZE);
  node.ipv4 = src->ipv4;
  node.port = src->port;
  node.valid = 1;
  return node;
}

static int lookup_path(superpeer_t *sp, const node_id_t *key, chord_node_t *path, unsigned cap,
                       unsigned *count);

static void handle_connection(superpeer_t *sp, int conn, struct sockaddr_in peer_addr) {
  uint8_t *in_buf = malloc(MAX_DATA_PAYLOAD_SZ);
  control_payload_t payload;
  msg_t msg;

  if (!in_buf) {
    net_close(conn);
    return;
  }
  memset(&payload, 0, sizeof payload);
  msg = recv_message(conn, in_buf, MAX_DATA_PAYLOAD_SZ, &payload, sizeof payload);
  if (msg.status != NET_OK) {
    free(in_buf);
    net_close(conn);
    return;
  }

  if (msg.header.msg_type == PING) {
    printf("RX PING\n");
    fflush(stdout);
    send_pong(conn, &msg.header, &sp->self_id);
  } else if (msg.header.msg_type == JOIN) {
    ack_t ack;
    error_t err;
    int ok;

    if (payload.join.ipv4 == 0) {
      payload.join.ipv4 = peer_addr.sin_addr.s_addr;
    }

    memset(&ack, 0, sizeof ack);
    memset(&err, 0, sizeof err);
    pthread_mutex_lock(&sp->members_lock);
    ok = superpeer_handle_join(sp, &msg.header, &payload.join, &ack, &err);
    if (ok) {
      member_table_print(&sp->members);
    }
    pthread_mutex_unlock(&sp->members_lock);
    if (ok) {
      send_ack(conn, &msg.header, &sp->self_id, &ack);
    } else {
      if (err.code == 0) {
        err.code = 1;
      }
      send_error(conn, &msg.header, &sp->self_id, err.code,
                 err.reason[0] ? (const char *)err.reason : "JOIN rejected");
    }
  } else if (msg.header.msg_type == LEAVE) {
    ack_t ack;

    memset(&ack, 0, sizeof ack);
    pthread_mutex_lock(&sp->members_lock);
    superpeer_handle_leave(sp, &msg.header, &payload.leave, &ack);
    pthread_mutex_unlock(&sp->members_lock);
    send_ack(conn, &msg.header, &sp->self_id, &ack);
  } else if (msg.header.msg_type == STORE) {
    ack_t ack;
    error_t err;
    int ok;

    memset(&ack, 0, sizeof ack);
    memset(&err, 0, sizeof err);
    ok = superpeer_handle_store(sp, &msg.header, in_buf, msg.header.pl_size, &ack, &err);
    if (ok) {
      send_ack(conn, &msg.header, &sp->self_id, &ack);
    } else {
      if (err.code == 0) {
        err.code = 1;
      }
      send_error(conn, &msg.header, &sp->self_id, err.code,
                 err.reason[0] ? (const char *)err.reason : "STORE rejected");
    }
  } else if (msg.header.msg_type == PUT) {
    char name[METADATA_FILENAME_MAX];
    const uint8_t *value = NULL;
    size_t value_len = 0;
    ack_t ack;

    memset(&ack, 0, sizeof ack);
    if (!put_request_unpack(name, sizeof name, &value, &value_len, in_buf, msg.header.pl_size) ||
        !smr_propose_put(sp, name, value, value_len)) {
      send_error(conn, &msg.header, &sp->self_id, 1, "PUT rejected");
    } else {
      memcpy(ack.node_id, sp->self_id.bytes, NODE_ID_SIZE);
      send_ack(conn, &msg.header, &sp->self_id, &ack);
    }
  } else if (msg.header.msg_type == LOG_APPEND) {
    smr_ingest_append(sp, conn, &msg.header, in_buf, msg.header.pl_size);
  } else if (msg.header.msg_type == PREPARE) {
    smr_ingest_prepare(sp, conn, &msg.header, in_buf, msg.header.pl_size);
  } else if (msg.header.msg_type == COMMIT || msg.header.msg_type == ABORT) {
    smr_ingest_decision(sp, conn, &msg.header, in_buf, msg.header.pl_size);
  } else if (msg.header.msg_type == SNAPSHOT) {
    smr_ingest_snapshot(sp, conn, &msg.header, in_buf, msg.header.pl_size);
  } else if (msg.header.msg_type == LOOKUP) {
    uint8_t reply[METADATA_PAYLOAD_MAX];
    size_t reply_len = 0;
    error_t err;
    int ok;

    memset(&err, 0, sizeof err);
    pthread_mutex_lock(&sp->metadata_lock);
    ok = superpeer_handle_lookup(sp, in_buf, msg.header.pl_size, reply, sizeof reply,
                                 &reply_len, &err);
    pthread_mutex_unlock(&sp->metadata_lock);
    if (ok) {
      send_raw(conn, &msg.header, &sp->self_id, STORE, reply, (uint32_t)reply_len);
    } else {
      send_error(conn, &msg.header, &sp->self_id, err.code ? err.code : 1,
                 err.reason[0] ? (const char *)err.reason : "LOOKUP rejected");
    }
  } else if (msg.header.msg_type == DOWNLOAD_REP) {
    ack_t ack;
    error_t err;
    int ok;

    memset(&ack, 0, sizeof ack);
    memset(&err, 0, sizeof err);
    pthread_mutex_lock(&sp->metadata_lock);
    ok = superpeer_handle_chunk_put(sp, &msg.header, in_buf, msg.header.pl_size, &ack, &err);
    pthread_mutex_unlock(&sp->metadata_lock);
    if (ok) {
      send_ack(conn, &msg.header, &sp->self_id, &ack);
    } else {
      send_error(conn, &msg.header, &sp->self_id, err.code ? err.code : 1,
                 err.reason[0] ? (const char *)err.reason : "DOWNLOAD_REP rejected");
    }
  } else if (msg.header.msg_type == DOWNLOAD_REQ) {
    uint8_t *reply = malloc(MAX_DATA_PAYLOAD_SZ);
    size_t reply_len = 0;
    error_t err;
    int ok = 0;

    memset(&err, 0, sizeof err);
    if (reply) {
      pthread_mutex_lock(&sp->metadata_lock);
      ok = superpeer_handle_chunk_get(sp, in_buf, msg.header.pl_size, reply, MAX_DATA_PAYLOAD_SZ,
                                     &reply_len, &err);
      pthread_mutex_unlock(&sp->metadata_lock);
    }
    if (ok) {
      send_raw(conn, &msg.header, &sp->self_id, DOWNLOAD_REP, reply, (uint32_t)reply_len);
    } else {
      send_error(conn, &msg.header, &sp->self_id, err.code ? err.code : 1,
                 err.reason[0] ? (const char *)err.reason : "DOWNLOAD_REQ rejected");
    }
    free(reply);
  } else if (msg.header.msg_type == HEARTBEAT){
	/* Heartbeat RX (CP3): only updates the sender, does not reply (fire-and-forget). */
	node_id_t sender;
	memcpy(&sender, msg.header.src_node, NODE_ID_SIZE);
	pthread_mutex_lock(&sp->members_lock);
	for(size_t i = 0; i<sp->members.count; i++){
		if(node_id_cmp(&sp->members.entries[i].id, &sender) == 0){
			sp->members.entries[i].last_heartbeat = (time_t)time(NULL);
			sp->members.entries[i].state = MEMBER_ALIVE; /* revive from SUSPECT if the silence was only a false suspicion */
			break;
		}
	}
	pthread_mutex_unlock(&sp->members_lock);
  } else if (msg.header.msg_type == GOSSIP) {
    gossip_member_t remote[GOSSIP_MAX_ENTRIES];
    gossip_member_t local_rows[GOSSIP_MAX_ENTRIES];
    node_id_t failed[GOSSIP_MAX_ENTRIES];
    node_id_t speaker;
    unsigned remote_count = 0;
    unsigned failed_count = 0;
    unsigned n_drop;
    uint8_t reply[2u + GOSSIP_MAX_ENTRIES * GOSSIP_ENTRY_WIRE_SIZE];
    ssize_t packed;
    unsigned local_count;

    memcpy(speaker.bytes, msg.header.src_node, NODE_ID_SIZE);
    if (!gossip_members_unpack(remote, GOSSIP_MAX_ENTRIES, &remote_count, in_buf, msg.header.pl_size)) {
      send_error(conn, &msg.header, &sp->self_id, 1, "malformed GOSSIP payload");
    } else {
      pthread_mutex_lock(&sp->members_lock);
      if (!member_apply_gossip(&sp->members, &sp->self_id, &speaker, remote, remote_count, failed,
                               GOSSIP_MAX_ENTRIES, &failed_count)) {
        failed_count = 0;
      }
      gossip_log_failed(&sp->members, failed, failed_count);
      local_count = gossip_snapshot(&sp->members, &sp->self_id, local_rows, GOSSIP_MAX_ENTRIES);
      pthread_mutex_unlock(&sp->members_lock);
      for (n_drop = 0; n_drop < failed_count; n_drop++) {
        chord_drop_node(&sp->chord, &failed[n_drop]);
      }
      packed = gossip_members_pack(local_rows, local_count, reply, sizeof reply);
      if (packed < 0) {
        send_error(conn, &msg.header, &sp->self_id, 1, "GOSSIP reply failed");
      } else {
        send_raw(conn, &msg.header, &sp->self_id, GOSSIP, reply, (uint32_t)packed);
      }
    }
  } else if (msg.header.msg_type == ELECTION) {
	/* RX ELECTION (CP4): comes from a lower-priority node. Replies OK and requests its
	   own election (this node, being higher, may win). */
	send_ok(conn, &sp->self_id);
	pthread_mutex_lock(&sp->coord_lock);
	sp->election_needed = 1;
	pthread_mutex_unlock(&sp->coord_lock);
  } else if (msg.header.msg_type == COORDINATOR) {
	/* RX COORDINATOR (CP4): records the new leader and becomes FOLLOWER (or LEADER if the
	   announcement carries its own NodeID). */
	node_id_t leader;
	char leader_hex[NODE_ID_HEX_SIZE];
	memcpy(&leader, msg.header.src_node, NODE_ID_SIZE);
	pthread_mutex_lock(&sp->coord_lock);
	sp->coordinator_id = leader;
	sp->has_coordinator = 1;
	sp->coord_role = (node_id_cmp(&leader, &sp->self_id) == 0) ? COORD_LEADER : COORD_FOLLOWER;
	pthread_mutex_unlock(&sp->coord_lock);
	node_id_to_hex(&leader, leader_hex, NODE_ID_HEX_SIZE);
	printf("COORDINATOR %s\n", leader_hex);
	fflush(stdout);
	smr_on_coordinator(sp, &leader, node_id_cmp(&leader, &sp->self_id) == 0);
  } else if (msg.header.msg_type == CLOSEST_PRECEDING) {
    node_id_t key;
    chord_node_t step;
    chord_peer_t peer;
    uint8_t reply[CHORD_CLOSEST_REP_SIZE];
    int done = 0;
    ssize_t n;

    if (msg.header.pl_size != CHORD_CLOSEST_REQ_SIZE) {
      send_error(conn, &msg.header, &sp->self_id, 1, "malformed CLOSEST_PRECEDING payload");
    } else {
      memcpy(key.bytes, in_buf, NODE_ID_SIZE);
      if (!chord_lookup_step(&sp->chord, &key, &done, &step)) {
        send_error(conn, &msg.header, &sp->self_id, 1, "chord lookup failed");
      } else {
        peer_from_node(&peer, &step);
        n = chord_closest_reply_pack(done ? (uint8_t)CHORD_STEP_DONE : (uint8_t)CHORD_STEP_NEXT,
                                     &peer, reply, sizeof reply);
        if (n < 0) {
          send_error(conn, &msg.header, &sp->self_id, 1, "malformed CLOSEST_PRECEDING payload");
        } else {
          send_raw(conn, &msg.header, &sp->self_id, CLOSEST_PRECEDING, reply, (uint32_t)n);
        }
      }
    }
  } else if (msg.header.msg_type == GET_PREDECESSOR) {
    chord_node_t pred;

    if (msg.header.pl_size != 0) {
      send_error(conn, &msg.header, &sp->self_id, 1, "malformed GET_PREDECESSOR payload");
    } else if (!chord_copy_predecessor(&sp->chord, &pred)) {
      send_error(conn, &msg.header, &sp->self_id, 1, "chord lookup failed");
    } else if (!pred.valid) {
      send_raw(conn, &msg.header, &sp->self_id, GET_PREDECESSOR, NULL, 0);
    } else {
      chord_peer_t peer;
      uint8_t reply[CHORD_NODE_WIRE_SIZE];

      peer_from_node(&peer, &pred);
      if (chord_peer_pack(&peer, reply) != 0) {
        send_error(conn, &msg.header, &sp->self_id, 1, "malformed GET_PREDECESSOR payload");
      } else {
        send_raw(conn, &msg.header, &sp->self_id, GET_PREDECESSOR, reply, CHORD_NODE_WIRE_SIZE);
      }
    }
  } else if (msg.header.msg_type == GET_SUCCESSORS) {
    chord_node_t nodes[CHORD_SUCCESSORS_MAX];
    chord_peer_t peers[CHORD_SUCCESSORS_MAX];
    uint8_t reply[1u + CHORD_SUCCESSORS_MAX * CHORD_NODE_WIRE_SIZE];
    unsigned count = 0;
    unsigned i;
    ssize_t n;

    if (msg.header.pl_size != 0) {
      send_error(conn, &msg.header, &sp->self_id, 1, "malformed GET_SUCCESSORS payload");
    } else if (!chord_copy_successors(&sp->chord, nodes, CHORD_SUCCESSORS_MAX, &count)) {
      send_error(conn, &msg.header, &sp->self_id, 1, "chord lookup failed");
    } else {
      for (i = 0; i < count; i++) {
        peer_from_node(&peers[i], &nodes[i]);
      }
      n = chord_successors_pack(count ? peers : NULL, count, reply, sizeof reply);
      if (n < 0) {
        send_error(conn, &msg.header, &sp->self_id, 1, "malformed GET_SUCCESSORS payload");
      } else {
        send_raw(conn, &msg.header, &sp->self_id, GET_SUCCESSORS, reply, (uint32_t)n);
      }
    }
  } else if (msg.header.msg_type == GET_STATE) {
    /* GET_STATE (CP4): ready-made text for `--cmd state`. LogIndex is the
       last applied index; the hash table names follow. */
    char text[MAX_CONTROL_PAYLOAD_SZ];
    size_t len = 0;
    size_t i;
    int w;
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t evictions = 0;

    if (msg.header.pl_size != 0) {
      send_error(conn, &msg.header, &sp->self_id, 1, "malformed GET_STATE payload");
    } else {
      pthread_mutex_lock(&sp->metadata_lock);
      pthread_mutex_lock(&sp->smr_lock);
      w = snprintf(text, sizeof text, "LogIndex %llu\nObjects: %zu\n",
                   (unsigned long long)sp->smr.last_applied, sp->metadata.count);
      if (w > 0 && (size_t)w < sizeof text) {
        len = (size_t)w;
      }
      /* Metadata Cache metrics (CP5): the miss rate is the complement. */
      lfu_stats(&sp->metadata_cache, &hits, &misses, &evictions);
      w = snprintf(text + len, sizeof text - len,
                   "Cache hits %llu misses %llu evictions %llu hit rate %llu%%\n",
                   (unsigned long long)hits, (unsigned long long)misses,
                   (unsigned long long)evictions,
                   (unsigned long long)(hits + misses ? hits * 100 / (hits + misses) : 0));
      if (w > 0 && (size_t)w < sizeof text - len) {
        len += (size_t)w;
      }
      for (i = 0; i < METADATA_TABLE_MAX; i++) {
        const metadata_slot_t *slot = &sp->metadata.slots[i];

        if (!slot->in_use) {
          continue;
        }
        w = snprintf(text + len, sizeof text - len, "%s v%u\n", slot->meta.filename,
                     (unsigned)slot->meta.version);
        if (w < 0 || (size_t)w >= sizeof text - len) {
          break; /* does not fit the control limit: truncate the list */
        }
        len += (size_t)w;
      }
      pthread_mutex_unlock(&sp->smr_lock);
      pthread_mutex_unlock(&sp->metadata_lock);
      send_raw(conn, &msg.header, &sp->self_id, GET_STATE, (const uint8_t *)text, (uint32_t)len);
    }
  } else if (msg.header.msg_type == NOTIFY) {
    ack_t ack;
    chord_node_t candidate;

    candidate = node_from_peer(&payload.notify);
    chord_apply_notify(&sp->chord, &candidate);
    memset(&ack, 0, sizeof ack);
    memcpy(ack.node_id, payload.notify.id, NODE_ID_SIZE);
    send_ack(conn, &msg.header, &sp->self_id, &ack);
  } else if (msg.header.msg_type == FIND_SUCCESSOR) {
    node_id_t key;
    chord_node_t path[CHORD_LOOKUP_PATH_MAX];
    chord_peer_t peers[CHORD_LOOKUP_PATH_MAX];
    uint8_t reply[2u + CHORD_LOOKUP_PATH_MAX * CHORD_NODE_WIRE_SIZE];
    unsigned count = 0;
    unsigned i;
    ssize_t n;

    if (msg.header.pl_size != NODE_ID_SIZE) {
      send_error(conn, &msg.header, &sp->self_id, 1, "malformed FIND_SUCCESSOR payload");
    } else {
      memcpy(key.bytes, in_buf, NODE_ID_SIZE);
      if (!lookup_path(sp, &key, path, CHORD_LOOKUP_PATH_MAX, &count) || count == 0) {
        send_error(conn, &msg.header, &sp->self_id, 1, "chord lookup failed");
      } else {
        for (i = 0; i < count; i++) {
          peer_from_node(&peers[i], &path[i]);
        }
        n = chord_lookup_path_pack(peers, count, reply, sizeof reply);
        if (n < 0) {
          send_error(conn, &msg.header, &sp->self_id, 1, "malformed FIND_SUCCESSOR payload");
        } else {
          send_raw(conn, &msg.header, &sp->self_id, FIND_SUCCESSOR, reply, (uint32_t)n);
        }
      }
    }
  } else {
    send_error(conn, &msg.header, &sp->self_id, 3, "unsupported message type");
  }

  free(in_buf);
  net_close(conn);
}

static void *connection_worker(void *arg) {
  conn_job_t *job = arg;

  handle_connection(job->sp, job->conn, job->peer_addr);
  free(job);
  return NULL;
}

/*
 * Heartbeat thread (CP3): runs forever, detached, alongside the accept loop.
 * Each wake-up (1s) does two things on the membership table:
 *   1. Judge: compares 'now - last_heartbeat' of each member against
 *      HEARTBEAT_TIMEOUT_SEC (15s) and demotes silent members to
 *      MEMBER_SUSPECT. The return to MEMBER_ALIVE happens on HEARTBEAT RX,
 *      in handle_connection. The SUSPECT->FAILED promotion comes from Gossip, when
 *      another Super Peer agrees.
 *   2. Send: every HEARTBEAT_SEC (5s) emits a heartbeat to the other
 *      Super Peers still considered alive (node_type == SUPERPEER and
 *      state != MEMBER_FAILED).
 * Judging happens every 1s (finer than sending, 5s) to ensure
 * the transition to SUSPECT is detected well before the timeout of the
 * test harness (FAILURE_TIMEOUT_SEC + 3s).
 * Send targets are copied into 'targets' while still inside members_lock;
 * the send itself (net_connect/send_heartbeat, blocking) runs after the
 * unlock, so JOIN/LEAVE/STORE/etc. are not blocked while connecting.
 */
static void *heartbeat_worker(void *arg) {
	superpeer_t* sp = arg;
	time_t last_hb = 0;
	unsigned sleep_interval_ms = 1000;

	char ip[INET_ADDRSTRLEN];
	char hex[NODE_ID_HEX_SIZE];
	while(1){
		time_t now = (time_t)time(NULL);
		int send_now = (now - last_hb >= HEARTBEAT_SEC);
		member_t targets[MEMBER_TABLE_MAX_SIZE];
		size_t target_count = 0;

		/* Coordinator snapshot before members_lock: coord_lock and members_lock
		   are never taken together (lock order). */
		node_id_t coord_id;
		int has_coord;
		int coord_lost = 0;
		pthread_mutex_lock(&sp->coord_lock);
		coord_id = sp->coordinator_id;
		has_coord = sp->has_coordinator;
		pthread_mutex_unlock(&sp->coord_lock);

		pthread_mutex_lock(&sp->members_lock);
		for(size_t i = 0; i < sp->members.count; i++){
			member_t* sel_member = &sp->members.entries[i];

			if(node_id_cmp(&sel_member->id, &sp->self_id) == 0) continue; /* never suspects itself */
			time_t age = now - sel_member->last_heartbeat;

			if(age >= HEARTBEAT_TIMEOUT_SEC && sel_member->state == MEMBER_ALIVE){
				sel_member->state = MEMBER_SUSPECT;
				sel_member->version++;
				inet_ntop(AF_INET, &sel_member->ipv4, ip, INET_ADDRSTRLEN);
				node_id_to_hex(&sel_member->id, hex, NODE_ID_HEX_SIZE);
				printf("SUSPECT %s %s:%d\n", hex, ip, sel_member->port);
			}
			/* CP4: the election waits for the FAILED confirmed by Gossip. SUSPECT alone does not trigger it. */
			if(has_coord && node_id_cmp(&sel_member->id, &coord_id) == 0 && sel_member->state == MEMBER_FAILED){
				coord_lost = 1;
			}
			if(send_now && sel_member->node_type == SUPERPEER && sel_member->state != MEMBER_FAILED && sel_member->state != MEMBER_REMOVED){
				targets[target_count++] = *sel_member;
			}
		}
		pthread_mutex_unlock(&sp->members_lock);

		if(coord_lost){
			pthread_mutex_lock(&sp->coord_lock);
			sp->has_coordinator = 0;
			sp->election_needed = 1;
			pthread_mutex_unlock(&sp->coord_lock);
		}

		if(send_now){
			for(size_t i = 0; i < target_count; i++){
				inet_ntop(AF_INET, &targets[i].ipv4, ip, INET_ADDRSTRLEN);
				int fd = net_connect(ip, targets[i].port);
				if(fd >= 0){
					if(send_heartbeat(fd, &sp->self_id) == NET_OK)
						printf("TX HEARTBEAT -> %s:%d\n", ip, targets[i].port);
					net_close(fd);
				}
			}
			last_hb = now;
		}

		sleep_ms(sleep_interval_ms);
	}

	return NULL;
}

/* Sets the socket receive timeout so the election RPC does not block
   waiting for an OK from a higher node that went down (honors ELECTION_TIMEOUT_SEC / RNF-010). */
static void set_recv_timeout(int fd, int seconds) {
	struct timeval tv;

	tv.tv_sec = seconds;
	tv.tv_usec = 0;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

/* Bully priority (CP4): `priority` column of the roster, found by IP+port.
   Outside the roster (or without a roster, C1/C2) it is 0. */
static uint32_t roster_priority(const superpeer_t *sp, uint32_t ipv4, uint16_t port) {
	for (size_t i = 0; i < sp->roster_count; i++) {
		if (sp->roster[i].ipv4 == ipv4 && sp->roster[i].port == port) {
			return sp->roster[i].priority;
		}
	}
	return 0;
}

/* Election order: 1 if @p m outranks this node. The roster priority decides and the
   NodeID only breaks ties, so without a roster everything follows the NodeID. */
static int outranks_self(const superpeer_t *sp, const member_t *m) {
	uint32_t pm = roster_priority(sp, m->ipv4, m->port);
	uint32_t ps = roster_priority(sp, sp->cfg.ipv4, sp->cfg.port);

	if (pm != ps) {
		return pm > ps;
	}
	return node_id_cmp(&m->id, &sp->self_id) > 0;
}

/* Election RPC: sends ELECTION to a higher-priority node and waits for the OK on the same
   socket. Returns 1 if an OK arrived (a higher node is alive), 0 otherwise
   (connection refused, timeout or error). The RPC itself tests whether the node is alive. */
static int election_contact(superpeer_t *sp, const member_t *higher) {
	char ip[INET_ADDRSTRLEN];
	uint8_t rbuf[HEADER_SIZE];
	msg_t reply;
	int fd;

	if (!inet_ntop(AF_INET, &higher->ipv4, ip, sizeof ip)) {
		return 0;
	}
	fd = net_connect(ip, higher->port);
	if (fd < 0) {
		return 0;
	}
	set_recv_timeout(fd, ELECTION_TIMEOUT_SEC);
	if (send_election(fd, &sp->self_id) != NET_OK) {
		net_close(fd);
		return 0;
	}
	reply = recv_message(fd, rbuf, sizeof rbuf, NULL, 0);
	net_close(fd);
	return reply.status == NET_OK && reply.header.msg_type == OK;
}

/* Announces the elected coordinator: COORDINATOR (one-way) to the other live Super
   Peers. Same pattern as the heartbeat: snapshot under members_lock, send outside it. */
static void broadcast_coordinator(superpeer_t *sp) {
	member_t targets[MEMBER_TABLE_MAX_SIZE];
	size_t count = 0;
	char ip[INET_ADDRSTRLEN];

	pthread_mutex_lock(&sp->members_lock);
	for (size_t i = 0; i < sp->members.count; i++) {
		member_t *m = &sp->members.entries[i];

		if (node_id_cmp(&m->id, &sp->self_id) == 0) {
			continue;
		}
		if (m->node_type == SUPERPEER && m->state != MEMBER_FAILED && m->state != MEMBER_REMOVED) {
			targets[count++] = *m;
		}
	}
	pthread_mutex_unlock(&sp->members_lock);

	for (size_t i = 0; i < count; i++) {
		int fd;

		if (!inet_ntop(AF_INET, &targets[i].ipv4, ip, sizeof ip)) {
			continue;
		}
		fd = net_connect(ip, targets[i].port);
		if (fd >= 0) {
			send_coordinator(fd, &sp->self_id);
			net_close(fd);
		}
	}
}

/* One round of the Bully election. Contacts the higher-priority Super Peers; if any
   replies OK, yields and waits for the COORDINATOR announcement (returns 0). If none replies,
   this node wins: becomes COORD_LEADER, records itself as coordinator and announces (returns 1). */
static int start_election(superpeer_t *sp) {
	member_t higher[MEMBER_TABLE_MAX_SIZE];
	size_t higher_count = 0;
	char hex[NODE_ID_HEX_SIZE];
	int got_ok = 0;

	pthread_mutex_lock(&sp->coord_lock);
	sp->coord_role = COORD_CANDIDATE;
	pthread_mutex_unlock(&sp->coord_lock);

	node_id_to_hex(&sp->self_id, hex, NODE_ID_HEX_SIZE);
	printf("ELECTION started by %s\n", hex);
	fflush(stdout);

	/* Snapshot of the higher-priority nodes (outranks_self). Includes ALIVE and SUSPECT:
	   the RPC itself is the liveness test; only FAILED/REMOVED are excluded. */
	pthread_mutex_lock(&sp->members_lock);
	for (size_t i = 0; i < sp->members.count; i++) {
		member_t *m = &sp->members.entries[i];

		if (m->node_type == SUPERPEER && m->state != MEMBER_FAILED && m->state != MEMBER_REMOVED &&
		    outranks_self(sp, m)) {
			higher[higher_count++] = *m;
		}
	}
	pthread_mutex_unlock(&sp->members_lock);

	for (size_t i = 0; i < higher_count; i++) {
		if (election_contact(sp, &higher[i])) {
			got_ok = 1;
		}
	}

	if (got_ok) {
		/* A live higher node exists: yield and wait for its COORDINATOR. */
		pthread_mutex_lock(&sp->coord_lock);
		if (sp->coord_role == COORD_CANDIDATE) {
			sp->coord_role = COORD_FOLLOWER;
		}
		pthread_mutex_unlock(&sp->coord_lock);
		return 0;
	}

	/* No higher node replied: this node wins. */
	pthread_mutex_lock(&sp->coord_lock);
	sp->coordinator_id = sp->self_id;
	sp->has_coordinator = 1;
	sp->coord_role = COORD_LEADER;
	pthread_mutex_unlock(&sp->coord_lock);

	printf("highest NodeID wins\nCOORDINATOR %s\n", hex);
	fflush(stdout);
	broadcast_coordinator(sp);
	smr_on_coordinator(sp, &sp->self_id, 1);
	return 1;
}

/*
 * Election thread (CP4): runs forever, detached, alongside the accept loop.
 * Triggers a Bully election when:
 *   - there is a pending request (election_needed), set by the failure detector
 *     (coordinator is no longer ALIVE) or by the RX of an ELECTION from a lower node; or
 *   - no coordinator is known yet, after the boot grace period
 *     (ELECTION_BOOT_GRACE_SEC), giving the membership time to fill.
 * When it yields to a higher node, waits COORDINATOR_WAIT_SEC for the announcement before
 * trying again, so the election is not restarted on every tick.
 */
static void *election_worker(void *arg) {
	superpeer_t *sp = arg;
	time_t start = (time_t)time(NULL);
	time_t defer_until = 0;

	while (1) {
		time_t now = (time_t)time(NULL);
		int needed;
		int has_coord;
		int trigger;

		pthread_mutex_lock(&sp->coord_lock);
		needed = sp->election_needed;
		sp->election_needed = 0;
		has_coord = sp->has_coordinator;
		pthread_mutex_unlock(&sp->coord_lock);

		trigger = needed;
		if (!has_coord && now - start >= ELECTION_BOOT_GRACE_SEC && now >= defer_until) {
			trigger = 1;
		}

		if (trigger) {
			if (start_election(sp) == 0) {
				defer_until = now + COORDINATOR_WAIT_SEC;
			}
		}

		sleep_ms(500);
	}

	return NULL;
}

#define CHORD_MAINT_PERIOD_MS 1000u
#define CHORD_JOIN_RETRY_MS 500u
#define CHORD_JOIN_TIMEOUT_MS 10000u

static uint64_t mono_ms(void) {
  struct timespec ts;

  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return (uint64_t)time(NULL) * 1000u;
  }
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int endpoint_is_self(const superpeer_t *sp, uint32_t ipv4, uint16_t port) {
  return sp && ipv4 == sp->cfg.ipv4 && port == sp->cfg.port;
}

static int connect_node(const chord_node_t *node) {
  char ip[INET_ADDRSTRLEN];

  if (!node || !node->valid || node->port == 0) {
    return -1;
  }
  if (!inet_ntop(AF_INET, &node->ipv4, ip, sizeof ip)) {
    return -1;
  }
  return net_connect(ip, node->port);
}

static void log_successor(const chord_node_t *node) {
  char ip[INET_ADDRSTRLEN];

  if (!node || !node->valid || !inet_ntop(AF_INET, &node->ipv4, ip, sizeof ip)) {
    return;
  }
  printf("Successor -> %s:%u\nFinger[0] -> %s:%u\n", ip, (unsigned)node->port, ip, (unsigned)node->port);
  fflush(stdout);
}

static void drop_failed(superpeer_t *sp, const chord_node_t *node) {
  chord_node_t before;
  chord_node_t after;
  unsigned n = 0;
  int had;

  if (!sp || !node || !node->valid || endpoint_is_self(sp, node->ipv4, node->port)) {
    return;
  }
  had = chord_copy_successors(&sp->chord, &before, 1, &n) && n == 1;
  if (!chord_drop_node(&sp->chord, &node->id)) {
    return;
  }
  n = 0;
  if (!had || !chord_copy_successors(&sp->chord, &after, 1, &n) || n != 1) {
    return;
  }
  if (node_id_cmp(&before.id, &after.id) != 0) {
    log_successor(&after);
  }
}

static void install_successor_list(superpeer_t *sp, const chord_node_t *list, unsigned count) {
  chord_node_t installed;
  unsigned n = 0;
  int changed = 0;

  if (!chord_install_successors(&sp->chord, list, count, &changed) || !changed) {
    return;
  }
  if (chord_copy_successors(&sp->chord, &installed, 1, &n) && n == 1) {
    log_successor(&installed);
  }
}

static void remember_superpeers(superpeer_t *sp, const chord_node_t *nodes, unsigned count) {
  unsigned i;

  pthread_mutex_lock(&sp->members_lock);
  for (i = 0; i < count; i++) {
    member_t member;
    const chord_node_t *node = &nodes[i];

    if (!node->valid || node->port == 0 || endpoint_is_self(sp, node->ipv4, node->port)) {
      continue;
    }
    if (member_table_find_addr(&sp->members, node->ipv4, node->port)) {
      continue;
    }
    memset(&member, 0, sizeof member);
    member.id = node->id;
    if (node_id_cmp(&member.id, &(node_id_t){0}) == 0 &&
        !node_id_from_endpoint(node->ipv4, node->port, &member.id)) {
      continue;
    }
    member.ipv4 = node->ipv4;
    member.port = node->port;
    member.node_type = SUPERPEER;
    member.state = MEMBER_ALIVE;
    member.last_heartbeat = time(NULL);
    member_table_insert_new(&sp->members, &member);
  }
  pthread_mutex_unlock(&sp->members_lock);
}

static int rpc_raw(const chord_node_t *dest, const node_id_t *self, uint16_t type, const uint8_t *payload,
                   uint32_t len, uint8_t *reply, uint32_t cap, msg_t *out) {
  uint8_t *frame;
  pl_header hdr;
  int fd;
  int ok;

  if (!dest || !self || !reply || !out || (len > 0 && !payload)) {
    return 0;
  }
  frame = malloc((size_t)HEADER_SIZE + len);
  if (!frame) {
    return 0;
  }
  fd = connect_node(dest);
  if (fd < 0) {
    free(frame);
    return 0;
  }
  memset(&hdr, 0, sizeof hdr);
  hdr.protocol_ver = PROTOCOL_VER;
  hdr.msg_type = type;
  hdr.time = (uint64_t)time(NULL);
  hdr.pl_size = len;
  memcpy(hdr.src_node, self->bytes, NODE_ID_SIZE);
  ok = simple_send(fd, frame, payload, len, &hdr) == NET_OK;
  if (ok) {
    *out = simple_recv(fd, reply, cap);
    ok = out->status == NET_OK;
  }
  net_close(fd);
  free(frame);
  return ok;
}

static int rpc_closest(superpeer_t *sp, const chord_node_t *dest, const node_id_t *key, int *done,
                       chord_node_t *out) {
  uint8_t reply[CHORD_CLOSEST_REP_SIZE];
  msg_t msg;
  uint8_t status = 0;
  chord_peer_t peer;

  if (endpoint_is_self(sp, dest->ipv4, dest->port)) {
    return chord_lookup_step(&sp->chord, key, done, out);
  }
  if (!rpc_raw(dest, &sp->self_id, CLOSEST_PRECEDING, key->bytes, NODE_ID_SIZE, reply, sizeof reply, &msg)) {
    return 0;
  }
  if (msg.header.msg_type != CLOSEST_PRECEDING ||
      !chord_closest_reply_unpack(&status, &peer, reply, msg.header.pl_size)) {
    return 0;
  }
  *done = status == CHORD_STEP_DONE;
  *out = node_from_peer(&peer);
  return 1;
}

/* Iterative lookup path. The first node is this process; the last is the owner. */
static int lookup_path(superpeer_t *sp, const node_id_t *key, chord_node_t *path, unsigned cap,
                       unsigned *count) {
  chord_node_t current;
  unsigned n = 0;
  unsigned hop;

  if (!sp || !key || !path || !count || cap == 0) {
    return 0;
  }
  pthread_mutex_lock(&sp->chord.lock);
  current = sp->chord.self;
  pthread_mutex_unlock(&sp->chord.lock);
  if (!current.valid) {
    return 0;
  }
  path[n++] = current;

  for (hop = 0; hop < CHORD_M && n < cap; hop++) {
    int done = 0;
    chord_node_t step;

    if (!rpc_closest(sp, &current, key, &done, &step) || !step.valid) {
      if (!endpoint_is_self(sp, current.ipv4, current.port)) {
        drop_failed(sp, &current);
      }
      return 0;
    }
    if (done) {
      if (step.ipv4 != path[n - 1].ipv4 || step.port != path[n - 1].port) {
        if (n >= cap) {
          return 0;
        }
        path[n++] = step;
      }
      *count = n;
      return 1;
    }
    if (endpoint_is_self(sp, step.ipv4, step.port) ||
        (step.ipv4 == current.ipv4 && step.port == current.port)) {
      return 0;
    }
    path[n++] = step;
    current = step;
  }
  return 0;
}

static int find_successor_from(superpeer_t *sp, chord_node_t current, const node_id_t *key, chord_node_t *out) {
  unsigned hop;

  for (hop = 0; hop < CHORD_M; hop++) {
    int done = 0;
    chord_node_t step;

    if (!rpc_closest(sp, &current, key, &done, &step)) {
      if (!endpoint_is_self(sp, current.ipv4, current.port)) {
        drop_failed(sp, &current);
      }
      return 0;
    }
    if (done) {
      *out = step;
      return step.valid;
    }
    if (!step.valid || endpoint_is_self(sp, step.ipv4, step.port) ||
        (step.ipv4 == current.ipv4 && step.port == current.port)) {
      return 0;
    }
    current = step;
  }
  return 0;
}

static int membership_join(superpeer_t *sp, const chord_node_t *dest) {
  join_t join;
  uint8_t raw[64];
  ack_t ack;
  msg_t msg;
  int fd;

  fd = connect_node(dest);
  if (fd < 0) {
    return 0;
  }
  memset(&join, 0, sizeof join);
  join.ipv4 = sp->cfg.ipv4;
  join.port = sp->cfg.port;
  join.node_type = SUPERPEER;
  if (send_join(fd, &sp->self_id, &join) != NET_OK) {
    net_close(fd);
    return 0;
  }
  msg = recv_message(fd, raw, sizeof raw, &ack, sizeof ack);
  net_close(fd);
  return msg.status == NET_OK && msg.header.msg_type == ACK;
}

static int try_join(superpeer_t *sp) {
  chord_node_t boot;
  chord_node_t succ;
  chord_node_t known[2];
  unsigned known_count = 0;

  memset(&boot, 0, sizeof boot);
  boot.ipv4 = sp->cfg.bootstrap[0].ipv4;
  boot.port = sp->cfg.bootstrap[0].port;
  boot.valid = 1;
  if (!node_id_from_endpoint(boot.ipv4, boot.port, &boot.id)) {
    return 0;
  }
  if (endpoint_is_self(sp, boot.ipv4, boot.port)) {
    return 1;
  }
  if (!find_successor_from(sp, boot, &sp->self_id, &succ) || !succ.valid) {
    return 0;
  }
  if (!endpoint_is_self(sp, succ.ipv4, succ.port)) {
    install_successor_list(sp, &succ, 1);
    known[known_count++] = succ;
  }
  if (!membership_join(sp, &boot)) {
    return 0;
  }
  known[known_count++] = boot;
  remember_superpeers(sp, known, known_count);
  return 1;
}

static int rpc_predecessor(superpeer_t *sp, const chord_node_t *dest, chord_node_t *out, int *present) {
  uint8_t reply[CHORD_NODE_WIRE_SIZE];
  msg_t msg;
  chord_peer_t peer;

  if (!rpc_raw(dest, &sp->self_id, GET_PREDECESSOR, NULL, 0, reply, sizeof reply, &msg)) {
    return 0;
  }
  if (msg.header.msg_type != GET_PREDECESSOR) {
    return 0;
  }
  if (msg.header.pl_size == 0) {
    *present = 0;
    return 1;
  }
  if (msg.header.pl_size != CHORD_NODE_WIRE_SIZE || chord_peer_unpack(&peer, reply) != 0) {
    return 0;
  }
  *out = node_from_peer(&peer);
  *present = out->valid;
  return 1;
}

static int same_endpoint(const chord_node_t *a, const chord_node_t *b) {
  return a->ipv4 == b->ipv4 && a->port == b->port;
}

static int pull_successors(superpeer_t *sp, const chord_node_t *succ, chord_node_t *list, unsigned *count) {
  uint8_t reply[1u + CHORD_SUCCESSORS_MAX * CHORD_NODE_WIRE_SIZE];
  msg_t msg;
  chord_peer_t peers[CHORD_SUCCESSORS_MAX];
  unsigned remote = 0;
  unsigned i;
  unsigned n;

  if (!rpc_raw(succ, &sp->self_id, GET_SUCCESSORS, NULL, 0, reply, sizeof reply, &msg)) {
    return 0;
  }
  if (msg.header.msg_type != GET_SUCCESSORS ||
      !chord_successors_unpack(peers, CHORD_SUCCESSORS_MAX, &remote, reply, msg.header.pl_size)) {
    return 0;
  }
  list[0] = *succ;
  n = 1;
  for (i = 0; i < remote && n < CHORD_R; i++) {
    chord_node_t node = node_from_peer(&peers[i]);
    unsigned j;
    int dup = endpoint_is_self(sp, node.ipv4, node.port);

    for (j = 0; j < n && !dup; j++) {
      dup = same_endpoint(&list[j], &node);
    }
    if (!dup && node.valid) {
      list[n++] = node;
    }
  }
  *count = n;
  return 1;
}

static int rpc_notify(superpeer_t *sp, const chord_node_t *dest) {
  chord_node_t self;
  chord_peer_t body;
  uint8_t frame[HEADER_SIZE + CHORD_NODE_WIRE_SIZE];
  uint8_t raw[64];
  ack_t ack;
  pl_header hdr;
  msg_t msg;
  int fd;

  pthread_mutex_lock(&sp->chord.lock);
  self = sp->chord.self;
  pthread_mutex_unlock(&sp->chord.lock);
  if (!self.valid) {
    return 0;
  }
  peer_from_node(&body, &self);
  fd = connect_node(dest);
  if (fd < 0) {
    return 0;
  }
  memset(&hdr, 0, sizeof hdr);
  hdr.protocol_ver = PROTOCOL_VER;
  hdr.msg_type = NOTIFY;
  hdr.time = (uint64_t)time(NULL);
  hdr.pl_size = CHORD_NODE_WIRE_SIZE;
  memcpy(hdr.src_node, sp->self_id.bytes, NODE_ID_SIZE);
  if (send_message(fd, frame, sizeof frame, &body, &hdr) != NET_OK) {
    net_close(fd);
    return 0;
  }
  msg = recv_message(fd, raw, sizeof raw, &ack, sizeof ack);
  net_close(fd);
  return msg.status == NET_OK && msg.header.msg_type == ACK;
}

/* Successor equals self: its predecessor is already in memory, no socket needed. */
static void stabilize(superpeer_t *sp) {
  chord_node_t self;
  chord_node_t succ;
  chord_node_t pred;
  chord_node_t learned;
  chord_node_t list[CHORD_R];
  unsigned n = 0;
  int present = 0;

  pthread_mutex_lock(&sp->chord.lock);
  self = sp->chord.self;
  succ = sp->chord.successors[0];
  pred = sp->chord.predecessor;
  pthread_mutex_unlock(&sp->chord.lock);
  if (!succ.valid) {
    return;
  }

  if (endpoint_is_self(sp, succ.ipv4, succ.port) && pred.valid &&
      !endpoint_is_self(sp, pred.ipv4, pred.port) &&
      chord_in_open(&self.id, &succ.id, &pred.id)) {
    install_successor_list(sp, &pred, 1);
    remember_superpeers(sp, &pred, 1);
    succ = pred;
  }
  if (endpoint_is_self(sp, succ.ipv4, succ.port)) {
    return;
  }
  if (!rpc_predecessor(sp, &succ, &learned, &present)) {
    drop_failed(sp, &succ);
    return;
  }
  if (present && learned.valid && !endpoint_is_self(sp, learned.ipv4, learned.port) &&
      chord_in_open(&self.id, &succ.id, &learned.id)) {
    succ = learned;
    install_successor_list(sp, &succ, 1);
    remember_superpeers(sp, &succ, 1);
  }
  if (endpoint_is_self(sp, succ.ipv4, succ.port)) {
    return;
  }
  if (!pull_successors(sp, &succ, list, &n)) {
    drop_failed(sp, &succ);
    return;
  }
  install_successor_list(sp, list, n);
  remember_superpeers(sp, list, n);
  if (!rpc_notify(sp, &succ)) {
    drop_failed(sp, &succ);
  }
}

static int rpc_ping(superpeer_t *sp, const chord_node_t *dest) {
  uint8_t frame[HEADER_SIZE];
  uint8_t reply[8];
  pl_header hdr;
  msg_t msg;
  int fd;

  fd = connect_node(dest);
  if (fd < 0) {
    return 0;
  }
  memset(&hdr, 0, sizeof hdr);
  hdr.protocol_ver = PROTOCOL_VER;
  hdr.msg_type = PING;
  hdr.time = (uint64_t)time(NULL);
  hdr.pl_size = 0;
  memcpy(hdr.src_node, sp->self_id.bytes, NODE_ID_SIZE);
  if (send_message(fd, frame, sizeof frame, NULL, &hdr) != NET_OK) {
    net_close(fd);
    return 0;
  }
  msg = simple_recv(fd, reply, sizeof reply);
  net_close(fd);
  return msg.status == NET_OK && msg.header.msg_type == PONG;
}

/* A predecessor equal to self opens no socket. Without a PONG, the field stays empty. */
static void check_predecessor(superpeer_t *sp) {
  chord_node_t pred;

  if (!chord_copy_predecessor(&sp->chord, &pred) || !pred.valid) {
    return;
  }
  if (endpoint_is_self(sp, pred.ipv4, pred.port)) {
    return;
  }
  if (rpc_ping(sp, &pred)) {
    return;
  }
  chord_clear_predecessor(&sp->chord);
}

static void log_finger(unsigned index, const chord_node_t *node) {
  char ip[INET_ADDRSTRLEN];

  if (!node || !node->valid || !inet_ntop(AF_INET, &node->ipv4, ip, sizeof ip)) {
    return;
  }
  printf("Finger[%u] -> %s:%u\n", index, ip, (unsigned)node->port);
  fflush(stdout);
}

/* One index at a time. If self+2^i still fits in (self, previous finger], copies without a socket. */
static void fix_one_finger(superpeer_t *sp, unsigned index) {
  chord_node_t self;
  chord_node_t previous;
  chord_node_t found;
  node_id_t start;
  int changed = 0;

  if (index >= CHORD_M) {
    return;
  }
  pthread_mutex_lock(&sp->chord.lock);
  self = sp->chord.self;
  previous = (index == 0) ? sp->chord.successors[0] : sp->chord.fingers[index - 1];
  pthread_mutex_unlock(&sp->chord.lock);
  if (!self.valid || !previous.valid || !chord_id_add_pow2(&self.id, index, &start)) {
    return;
  }

  if (chord_in_half_open(&self.id, &previous.id, &start)) {
    found = previous;
  } else if (!find_successor_from(sp, self, &start, &found) || !found.valid) {
    found = previous;
  }
  if (!chord_set_finger(&sp->chord, index, &found, &changed)) {
    return;
  }
  if (changed) {
    log_finger(index, &found);
  }
  remember_superpeers(sp, &found, 1);
}

static void *chord_maintenance(void *arg) {
  superpeer_t *sp = arg;
  const int alone = sp->cfg.bootstrap_count <= 0 ||
                    endpoint_is_self(sp, sp->cfg.bootstrap[0].ipv4, sp->cfg.bootstrap[0].port);
  int joined = alone;
  uint64_t start = mono_ms();
  uint64_t next_join = start;
  uint64_t next_stab = start;
  chord_node_t succ;
  unsigned n = 0;
  unsigned finger_i = 0;

  if (chord_copy_successors(&sp->chord, &succ, 1, &n) && n == 1) {
    log_successor(&succ);
  }

  while (1) {
    uint64_t now = mono_ms();
    uint64_t wake;

    if (!joined && now >= next_join) {
      if (now - start >= CHORD_JOIN_TIMEOUT_MS) {
        joined = 1;
      } else {
        if (try_join(sp)) {
          joined = 1;
        }
        next_join = mono_ms() + CHORD_JOIN_RETRY_MS;
      }
    }
    now = mono_ms();
    if (now >= next_stab) {
      stabilize(sp);
      fix_one_finger(sp, finger_i);
      finger_i = (finger_i + 1u) % CHORD_M;
      check_predecessor(sp);
      next_stab = mono_ms() + CHORD_MAINT_PERIOD_MS;
    }
    now = mono_ms();
    wake = next_stab;
    if (!joined && next_join < wake) {
      wake = next_join;
    }
    if (wake > now) {
      sleep_ms((unsigned)(wake - now));
    }
  }
  return NULL;
}

/* One neighbor at a time, round-robin. The table copy is taken and the lock released before the socket. */
static int gossip_pick_neighbor(superpeer_t *sp, unsigned *cursor, member_t *out,
                                gossip_member_t *rows, unsigned *row_count) {
  size_t i;
  unsigned eligible = 0;
  unsigned target;
  unsigned seen = 0;
  int found = 0;

  pthread_mutex_lock(&sp->members_lock);
  for (i = 0; i < sp->members.count; i++) {
    const member_t *member = &sp->members.entries[i];

    if (member->node_type == SUPERPEER && member->state != MEMBER_FAILED &&
        member->state != MEMBER_REMOVED && member->port != 0 &&
        node_id_cmp(&member->id, &sp->self_id) != 0) {
      eligible++;
    }
  }
  if (eligible > 0) {
    target = *cursor % eligible;
    (*cursor)++;
    for (i = 0; i < sp->members.count; i++) {
      const member_t *member = &sp->members.entries[i];

      if (member->node_type != SUPERPEER || member->state == MEMBER_FAILED ||
          member->state == MEMBER_REMOVED || member->port == 0 ||
          node_id_cmp(&member->id, &sp->self_id) == 0) {
        continue;
      }
      if (seen == target) {
        *out = *member;
        found = 1;
        break;
      }
      seen++;
    }
  }
  *row_count = gossip_snapshot(&sp->members, &sp->self_id, rows, GOSSIP_MAX_ENTRIES);
  pthread_mutex_unlock(&sp->members_lock);
  return found;
}

static void gossip_exchange(superpeer_t *sp, const member_t *neighbor, const gossip_member_t *rows,
                            unsigned row_count) {
  uint8_t payload[2u + GOSSIP_MAX_ENTRIES * GOSSIP_ENTRY_WIRE_SIZE];
  uint8_t reply[2u + GOSSIP_MAX_ENTRIES * GOSSIP_ENTRY_WIRE_SIZE];
  gossip_member_t remote[GOSSIP_MAX_ENTRIES];
  node_id_t failed[GOSSIP_MAX_ENTRIES];
  chord_node_t dest;
  node_id_t speaker;
  msg_t msg;
  ssize_t packed;
  unsigned remote_count = 0;
  unsigned failed_count = 0;
  unsigned i;
  char ip[INET_ADDRSTRLEN];

  packed = gossip_members_pack(rows, row_count, payload, sizeof payload);
  if (packed < 0 || !inet_ntop(AF_INET, &neighbor->ipv4, ip, sizeof ip)) {
    return;
  }
  memset(&dest, 0, sizeof dest);
  memcpy(dest.id.bytes, neighbor->id.bytes, NODE_ID_SIZE);
  dest.ipv4 = neighbor->ipv4;
  dest.port = neighbor->port;
  dest.valid = 1;
  if (!rpc_raw(&dest, &sp->self_id, GOSSIP, payload, (uint32_t)packed, reply, sizeof reply, &msg) ||
      msg.header.msg_type != GOSSIP ||
      !gossip_members_unpack(remote, GOSSIP_MAX_ENTRIES, &remote_count, reply, msg.header.pl_size)) {
    return;
  }
  memcpy(speaker.bytes, msg.header.src_node, NODE_ID_SIZE);
  pthread_mutex_lock(&sp->members_lock);
  if (!member_apply_gossip(&sp->members, &sp->self_id, &speaker, remote, remote_count, failed,
                           GOSSIP_MAX_ENTRIES, &failed_count)) {
    failed_count = 0;
  }
  gossip_log_failed(&sp->members, failed, failed_count);
  pthread_mutex_unlock(&sp->members_lock);
  for (i = 0; i < failed_count; i++) {
    chord_drop_node(&sp->chord, &failed[i]);
  }
  printf("TX GOSSIP -> %s:%u\n", ip, (unsigned)neighbor->port);
  fflush(stdout);
}

static void *gossip_worker(void *arg) {
  superpeer_t *sp = arg;
  unsigned cursor = 0;

  while (1) {
    member_t neighbor;
    gossip_member_t rows[GOSSIP_MAX_ENTRIES];
    unsigned row_count = 0;

    if (gossip_pick_neighbor(sp, &cursor, &neighbor, rows, &row_count)) {
      gossip_exchange(sp, &neighbor, rows, row_count);
    }
    sleep_ms(GOSSIP_SEC * 1000u);
  }
  return NULL;
}

int superpeer_run(superpeer_t *sp) {
  pthread_t maintenance;
  pthread_t hb;
  pthread_t gossip;
  pthread_t election;

  if (!sp || sp->listend_fd < 0) {
    return 0;
  }

  /* No graceful shutdown: the harness uses kill -9. Failing to create a thread
   * does not prevent accept. */
  if (pthread_create(&hb, NULL, heartbeat_worker, sp) == 0) {
    pthread_detach(hb);
  }
  if (pthread_create(&gossip, NULL, gossip_worker, sp) == 0) {
    pthread_detach(gossip);
  }
  if (pthread_create(&election, NULL, election_worker, sp) == 0) {
    pthread_detach(election);
  }
  if (pthread_create(&maintenance, NULL, chord_maintenance, sp) == 0) {
    pthread_detach(maintenance);
  } else {
    fprintf(stderr, "superpeer_run: chord maintenance thread failed\n");
  }

  while (1) {
    pthread_t th;
    conn_job_t *job = malloc(sizeof *job);

    if (!job) {
      sleep_ms(50);
      continue;
    }
    job->sp = sp;
    memset(&job->peer_addr, 0, sizeof job->peer_addr);
    job->conn = net_accept(sp->listend_fd, &job->peer_addr);
    if (job->conn < 0) {
      free(job);
      sleep_ms(50);
      continue;
    }
    if (pthread_create(&th, NULL, connection_worker, job) != 0) {
      connection_worker(job);
      continue;
    }
    pthread_detach(th);
  }
}
