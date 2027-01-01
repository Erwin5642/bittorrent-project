#include <arpa/inet.h>
#include <netinet/in.h>

#include "common/network.h"
#include "common/protocol.h"
#include "superpeer/chord.h"
#include "superpeer/superpeer.h"
#include "utils/test_utils.h"

#include <string.h>

/**
 * @file test_chord.c
 * @brief Ring arithmetic and the single-node ring, without sockets.
 */

static node_id_t id_byte(unsigned index, uint8_t value) {
  node_id_t id;

  memset(&id, 0, sizeof id);
  id.bytes[index] = value;
  return id;
}

static void test_add_pow2(void) {
  node_id_t zero;
  node_id_t out;
  node_id_t full;

  memset(&zero, 0, sizeof zero);
  memset(&full, 0xff, sizeof full);

  expect(chord_id_add_pow2(NULL, 0, &out) == 0, "add without source fails");
  expect(chord_id_add_pow2(&zero, CHORD_M, &out) == 0, "out-of-range exponent fails");

  expect(chord_id_add_pow2(&zero, 0, &out) == 1, "2^0");
  expect(out.bytes[NODE_ID_SIZE - 1] == 1, "2^0 lands on the last byte");

  expect(chord_id_add_pow2(&zero, 255, &out) == 1, "2^255");
  expect(out.bytes[0] == 0x80, "2^255 lands on the high bit");

  out = id_byte(NODE_ID_SIZE - 1, 0xff);
  expect(chord_id_add_pow2(&out, 0, &out) == 1, "carry across bytes");
  expect(out.bytes[NODE_ID_SIZE - 1] == 0, "low byte wrapped to zero");
  expect(out.bytes[NODE_ID_SIZE - 2] == 1, "carry went to the previous byte");

  expect(chord_id_add_pow2(&full, 0, &out) == 1, "wraps around zero");
  expect(node_id_cmp(&out, &zero) == 0, "0xff..ff + 1 == 0");
}

static void test_intervals(void) {
  node_id_t a = id_byte(NODE_ID_SIZE - 1, 1);
  node_id_t b = id_byte(NODE_ID_SIZE - 1, 5);
  node_id_t mid = id_byte(NODE_ID_SIZE - 1, 3);
  node_id_t high = id_byte(0, 1);
  node_id_t low = id_byte(NODE_ID_SIZE - 1, 1);

  expect(chord_in_open(NULL, &b, &mid) == 0, "interval without endpoint fails");
  expect(chord_in_open(&a, &a, &b) == 1, "equal endpoints cover the ring");
  expect(chord_in_half_open(&a, &a, &a) == 1, "equal half-open interval covers its own id");

  expect(chord_in_open(&a, &b, &mid) == 1, "(1, 5) contains 3");
  expect(chord_in_open(&a, &b, &a) == 0, "(1, 5) excludes 1");
  expect(chord_in_open(&a, &b, &b) == 0, "(1, 5) excludes 5");
  expect(chord_in_half_open(&a, &b, &b) == 1, "(1, 5] contains 5");
  expect(chord_in_half_open(&a, &b, &a) == 0, "(1, 5] excludes 1");

  expect(chord_in_open(&high, &low, &a) == 0, "wrap-around does not contain the low middle of (high, low)");
  expect(chord_in_half_open(&b, &a, &high) == 1, "(5, 1] contains ids past zero");
}

static chord_node_t sample(uint8_t mark, uint16_t port) {
  chord_node_t node;

  memset(&node, 0, sizeof node);
  node.id = id_byte(NODE_ID_SIZE - 1, mark);
  node.ipv4 = 0x0100007f;
  node.port = port;
  node.valid = 1;
  return node;
}

static void test_solo_ring(void) {
  chord_t chord;
  chord_node_t self;
  chord_node_t nearer;
  chord_node_t farther;
  chord_node_t found;
  node_id_t key;

  self = sample(10, 5101);
  expect(chord_init(NULL) == 0, "null init fails");
  expect(chord_init(&chord) == 1, "init");
  expect(chord_create(&chord, &self.id, 0x0100007f, 5101) == 1, "creates single-node ring");
  expect(chord.successors[0].valid == 1, "successor filled");
  expect(node_id_cmp(&chord.successors[0].id, &chord.self.id) == 0, "successor is the node itself");
  expect(chord.predecessor.valid == 0, "no predecessor");
  expect(chord.fingers[0].port == 5101, "finger 0 points to its own port");
  expect(chord.fingers[CHORD_M - 1].valid == 1, "last finger filled");

  nearer = sample(4, 5102);
  farther = sample(1, 5103);
  expect(chord_apply_notify(&chord, &nearer) == 1, "adopts the first predecessor");
  expect(chord.predecessor.port == 5102, "predecessor is 5102");
  expect(chord_apply_notify(&chord, &farther) == 1, "farther notification");
  expect(chord.predecessor.port == 5102, "predecessor stays 5102");
  expect(chord_apply_notify(&chord, &chord.self) == 1, "notification from itself");
  expect(chord.predecessor.port == 5102, "itself does not become predecessor");

  key = id_byte(NODE_ID_SIZE - 1, 9);
  chord.fingers[3] = nearer;
  expect(chord_closest_preceding(&chord, &key, &found) == 1, "next hop");
  expect(found.port == 5102, "picks the finger before the key");

  chord.successors[0] = nearer;
  chord.successors[1] = farther;
  expect(chord_drop_node(&chord, &nearer.id) == 1, "removes the successor");
  expect(chord.successors[0].port == 5103, "next in the list takes over");
  expect(chord.predecessor.valid == 0, "predecessor removed too");
  expect(chord.fingers[3].port == 5103, "finger of the removed node points to the new successor");

  expect(chord_apply_notify(&chord, &nearer) == 1, "restores a predecessor");
  expect(chord_clear_predecessor(NULL) == 0, "clearing null predecessor fails");
  expect(chord_clear_predecessor(&chord) == 1, "clears the predecessor");
  expect(chord.predecessor.valid == 0, "predecessor is empty");
  expect(chord.successors[0].port == 5103, "clearing the predecessor leaves the successor alone");

  chord_shutdown(&chord);
}

static void test_install_successors(void) {
  chord_t chord;
  chord_node_t self;
  chord_node_t next;
  chord_node_t third;
  chord_node_t list[2];
  int changed = 0;

  self = sample(10, 5101);
  next = sample(20, 5102);
  third = sample(30, 5103);
  expect(chord_init(&chord) == 1, "list init");
  expect(chord_create(&chord, &self.id, 0x0100007f, 5101) == 1, "list ring");
  expect(chord_install_successors(NULL, &next, 1, &changed) == 0, "list without ring fails");
  expect(chord_install_successors(&chord, &next, 0, &changed) == 0, "empty list fails");
  list[0] = next;
  list[1] = third;
  expect(chord_install_successors(&chord, list, 2, &changed) == 1, "installs two successors");
  expect(changed == 1, "successor changed");
  expect(chord.successors[0].port == 5102, "immediate successor");
  expect(chord.successors[1].port == 5103, "second successor");
  expect(chord.successors[2].valid == 0, "third slot was cleared");
  expect(chord.fingers[0].port == 5102, "finger 0 follows the successor");
  expect(chord.fingers[1].port == 5101, "other fingers stay");
  changed = 1;
  expect(chord_install_successors(&chord, list, 2, &changed) == 1, "reinstalls the same list");
  expect(changed == 0, "same successor is not a change");
  chord_shutdown(&chord);
}

static void test_set_finger(void) {
  chord_t chord;
  chord_node_t self;
  chord_node_t hop;
  node_id_t owner;
  node_id_t succ;
  node_id_t start;
  int changed = 0;

  self = sample(10, 5101);
  hop = sample(40, 5104);
  expect(chord_init(&chord) == 1, "finger init");
  expect(chord_create(&chord, &self.id, 0x0100007f, 5101) == 1, "finger ring");
  expect(chord_set_finger(NULL, 1, &hop, &changed) == 0, "finger without ring fails");
  expect(chord_set_finger(&chord, CHORD_M, &hop, &changed) == 0, "out-of-range index fails");
  expect(chord_set_finger(&chord, 2, &hop, &changed) == 1, "sets finger 2");
  expect(changed == 1, "finger 2 changed");
  expect(chord.fingers[2].port == 5104, "finger 2 points to 5104");
  expect(chord.fingers[0].port == 5101, "finger 0 does not follow 2");
  expect(chord.successors[0].port == 5101, "successor does not change with the finger");
  changed = 1;
  expect(chord_set_finger(&chord, 2, &hop, &changed) == 1, "rewrites the same finger");
  expect(changed == 0, "same finger is not a change");

  owner = id_byte(NODE_ID_SIZE - 1, 10);
  succ = id_byte(NODE_ID_SIZE - 1, 20);
  expect(chord_id_add_pow2(&owner, 0, &start) == 1, "start of finger 0");
  expect(chord_in_half_open(&owner, &succ, &start) == 1, "self+1 still fits in the successor");
  expect(chord_id_add_pow2(&owner, 4, &start) == 1, "start of finger 4");
  expect(chord_in_half_open(&owner, &succ, &start) == 0, "self+16 is past the successor");
  expect(chord_in_half_open(&owner, &owner, &start) == 1, "lone node covers any start");
  chord_shutdown(&chord);
}

static void test_lookup_step(void) {
  chord_t chord;
  chord_node_t self;
  chord_node_t pred;
  chord_node_t copied[CHORD_SUCCESSORS_MAX];
  chord_node_t step;
  node_id_t key;
  unsigned count = 99;
  int done = 0;

  self = sample(10, 5101);
  expect(chord_init(&chord) == 1, "step init");
  expect(chord_create(&chord, &self.id, 0x0100007f, 5101) == 1, "step ring");

  key = id_byte(NODE_ID_SIZE - 1, 3);
  expect(chord_lookup_step(&chord, &key, &done, &step) == 1, "step on single-node ring");
  expect(done == 1, "key fits in (self, self]");
  expect(step.port == 5101, "returned successor is the node itself");

  expect(chord_copy_predecessor(&chord, &pred) == 1, "copies empty predecessor");
  expect(pred.valid == 0, "no predecessor yet");
  expect(chord_copy_successors(&chord, copied, CHORD_SUCCESSORS_MAX, &count) == 1,
         "copies successors");
  expect(count == 1, "only the node itself is in the list");
  expect(copied[0].port == 5101, "copied successor");

  expect(chord_lookup_step(NULL, &key, &done, &step) == 0, "step without ring fails");
  expect(chord_copy_successors(&chord, copied, 0, &count) == 0, "zero capacity fails");

  chord_shutdown(&chord);
}

static void test_chord_wire(void) {
  chord_peer_t in;
  chord_peer_t out;
  chord_peer_t list[2];
  chord_peer_t got[CHORD_SUCCESSORS_MAX];
  uint8_t raw[CHORD_NODE_WIRE_SIZE];
  uint8_t reply[CHORD_CLOSEST_REP_SIZE];
  uint8_t succ[1u + 2u * CHORD_NODE_WIRE_SIZE];
  uint8_t frame[HEADER_SIZE + CHORD_NODE_WIRE_SIZE];
  uint8_t bad[4];
  pl_header hdr;
  pl_header out_hdr;
  uint8_t done = 9;
  unsigned count = 0;
  ssize_t n;
  uint16_t port_be;

  memset(&in, 0, sizeof in);
  in.id[0] = 0xab;
  in.id[NODE_ID_SIZE - 1] = 0xcd;
  in.ipv4 = 0x0100007f;
  in.port = 5103;

  expect(chord_peer_pack(NULL, raw) == -1, "pack without source fails");
  expect(chord_peer_pack(&in, raw) == 0, "node pack");
  expect(raw[0] == 0xab, "NodeID at the start");
  memcpy(&port_be, raw + NODE_ID_SIZE + 4, 2);
  expect(ntohs(port_be) == 5103, "port in big-endian");
  expect(chord_peer_unpack(&out, raw) == 0, "node unpack");
  expect(out.port == 5103, "port returns to host order");
  expect(out.ipv4 == in.ipv4, "IPv4 stays in network order");
  expect(memcmp(out.id, in.id, NODE_ID_SIZE) == 0, "NodeID intact");

  expect(chord_closest_reply_pack(2, &in, reply, sizeof reply) == -1, "out-of-range status fails");
  n = chord_closest_reply_pack(CHORD_STEP_DONE, &in, reply, sizeof reply);
  expect(n == (ssize_t)CHORD_CLOSEST_REP_SIZE, "closest reply is 39 bytes");
  expect(chord_closest_reply_unpack(&done, &out, reply, (size_t)n) == 1, "closest unpack");
  expect(done == CHORD_STEP_DONE, "lookup-done status");
  expect(out.port == 5103, "reply node");
  expect(chord_closest_reply_unpack(&done, &out, reply, CHORD_CLOSEST_REP_SIZE - 1) == 0,
         "truncated closest fails");

  list[0] = in;
  list[1] = in;
  list[1].port = 5104;
  expect(chord_successors_pack(list, 4, succ, sizeof succ) == -1, "count above 3 fails");
  n = chord_successors_pack(list, 2, succ, sizeof succ);
  expect(n == (ssize_t)(1u + 2u * CHORD_NODE_WIRE_SIZE), "list of two successors");
  expect(chord_successors_unpack(got, CHORD_SUCCESSORS_MAX, &count, succ, (size_t)n) == 1,
         "list unpack");
  expect(count == 2 && got[1].port == 5104, "second successor");
  bad[0] = 2;
  expect(chord_successors_unpack(got, CHORD_SUCCESSORS_MAX, &count, bad, sizeof bad) == 0,
         "truncated list fails");
  n = chord_successors_pack(NULL, 0, succ, sizeof succ);
  expect(n == 1 && succ[0] == 0, "empty list is just the count");

  memset(&hdr, 0, sizeof hdr);
  hdr.protocol_ver = PROTOCOL_VER;
  hdr.msg_type = NOTIFY;
  hdr.pl_size = CHORD_NODE_WIRE_SIZE;
  n = serialize_message(frame, sizeof frame, &in, &hdr);
  expect(n == (ssize_t)(HEADER_SIZE + CHORD_NODE_WIRE_SIZE), "NOTIFY serialized");
  memset(&out, 0, sizeof out);
  expect(deserialize_message(frame, (size_t)n, &out_hdr, &out) == NET_OK, "NOTIFY deserialized");
  expect(out_hdr.msg_type == NOTIFY, "NOTIFY type");
  expect(out.port == 5103, "NOTIFY port");
  expect(payload_size_for(NOTIFY) == (int32_t)CHORD_NODE_WIRE_SIZE, "NOTIFY has fixed size");
  expect(payload_size_for(CLOSEST_PRECEDING) < 0, "closest accepts request and reply");
  expect(payload_size_for(GET_PREDECESSOR) < 0, "predecessor accepts empty body");
  expect(message_type_name(GET_SUCCESSORS)[0] == 'G', "GET_SUCCESSORS name");
  expect(payload_size_for(FIND_SUCCESSOR) < 0, "lookup accepts variable path");

  {
    chord_peer_t hops[2];
    chord_peer_t back[2];
    uint8_t raw[2u + 2u * CHORD_NODE_WIRE_SIZE];
    unsigned got = 0;
    ssize_t bytes;

    memset(hops, 0, sizeof hops);
    hops[0].port = 5101;
    hops[1].port = 5105;
    hops[1].id[0] = 0xab;
    bytes = chord_lookup_path_pack(hops, 2, raw, sizeof raw);
    expect(bytes == (ssize_t)(2u + 2u * CHORD_NODE_WIRE_SIZE), "two-hop path");
    expect(chord_lookup_path_unpack(back, 2, &got, raw, (size_t)bytes) == 1, "path read");
    expect(got == 2 && back[0].port == 5101 && back[1].port == 5105, "path ports");
    expect(back[1].id[0] == 0xab, "owner id");
    expect(chord_lookup_path_pack(hops, CHORD_LOOKUP_PATH_MAX + 1, raw, sizeof raw) < 0,
           "path too long fails");
  }
}

static void test_gossip_wire(void) {
  gossip_member_t row;
  gossip_member_t back[2];
  uint8_t raw[2u + GOSSIP_ENTRY_WIRE_SIZE];
  unsigned count = 0;
  ssize_t bytes;
  uint16_t port_be;

  memset(&row, 0, sizeof row);
  row.id[0] = 0xab;
  row.ipv4 = htonl(0x7f000001);
  row.port = 5103;
  row.node_type = SUPERPEER;
  row.state = MEMBER_SUSPECT;
  row.last_heartbeat = 0x0102030405060708ull;
  row.version = 7;

  bytes = gossip_members_pack(&row, 1, raw, sizeof raw);
  expect(bytes == (ssize_t)(2u + GOSSIP_ENTRY_WIRE_SIZE), "one gossip row");
  memcpy(&port_be, raw + 2 + NODE_ID_SIZE + 4, 2);
  expect(ntohs(port_be) == 5103, "gossip port in big-endian");
  expect(gossip_members_unpack(back, 2, &count, raw, (size_t)bytes) == 1, "gossip unpack");
  expect(count == 1 && back[0].port == 5103, "port returns to host order");
  expect(back[0].state == MEMBER_SUSPECT && back[0].version == 7, "state and version");
  expect(back[0].last_heartbeat == row.last_heartbeat, "64-bit heartbeat");
  expect(back[0].ipv4 == row.ipv4, "IPv4 stays in network order");
  expect(gossip_members_pack(&row, GOSSIP_MAX_ENTRIES + 1, raw, sizeof raw) < 0,
         "digest too long fails");
  expect(gossip_members_unpack(back, 2, &count, raw, 3) == 0, "truncated gossip fails");

  row.state = 9;
  expect(gossip_members_pack(&row, 1, raw, sizeof raw) < 0, "invalid state fails");
}

int main(void) {
  test_add_pow2();
  test_intervals();
  test_solo_ring();
  test_install_successors();
  test_set_finger();
  test_lookup_step();
  test_chord_wire();
  test_gossip_wire();
  return test_report();
}
