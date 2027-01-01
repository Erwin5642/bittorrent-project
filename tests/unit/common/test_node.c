#include "common/node.h"
#include "utils/test_utils.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>

/**
 * @file test_node.c
 * @brief Unit tests for NodeID, UUID and SHA-256.
 */

/**
 * @brief Converts 64 hex characters into a 32-byte NodeID.
 * @param hex Hex digest (lowercase or uppercase).
 * @param out Destination; allocated by the caller.
 * @return 1 if the parse is valid, 0 otherwise.
 */
static int parse_hex32(const char *hex, node_id_t *out) {
  size_t i;

  if (strlen(hex) != NODE_ID_SIZE * 2) {
    return 0;
  }
  for (i = 0; i < NODE_ID_SIZE; i++) {
    unsigned int byte;
    if (sscanf(hex + (i * 2), "%2x", &byte) != 1) {
      return 0;
    }
    out->bytes[i] = (uint8_t)byte;
  }
  return 1;
}

/**
 * @brief Converts a dotted-quad IPv4 to network byte order.
 * @param s Address in "a.b.c.d" format.
 * @return Address in network byte order, or 0 if inet_pton fails.
 */
static uint32_t ipv4_from_str(const char *s) {
  uint32_t addr;

  if (inet_pton(AF_INET, s, &addr) != 1) {
    fprintf(stderr, "inet_pton failed for %s\n", s);
    return 0;
  }
  return addr;
}

/**
 * @brief Fills the UUID with sequential bytes starting at @p start.
 * @param uuid Destination.
 * @param start First byte (the following ones are start+1, start+2, ...).
 */
static void fill_uuid(node_uuid_t *uuid, int start) {
  int i;

  for (i = 0; i < NODE_UUID_SIZE; i++) {
    uuid->bytes[i] = (uint8_t)(start + i);
  }
}

/**
 * @brief Checks the 127.0.0.1:8080 vector with zero UUID against a known SHA-256.
 */
static void test_known_vector_localhost(void) {
  node_uuid_t uuid;
  node_id_t got;
  node_id_t want;

  memset(&uuid, 0, sizeof uuid);
  expect(parse_hex32("a92ddf0e5cc69064169ec0c8d00a9a53824ff98275840966ec6ea42fc775c56e", &want),
         "parse localhost vector");
  expect(node_id_generate(ipv4_from_str("127.0.0.1"), 8080, &uuid, &got) == 1, "generate 127.0.0.1:8080");
  expect(memcmp(got.bytes, want.bytes, NODE_ID_SIZE) == 0,
         "NodeID 127.0.0.1:8080 UUID zero matches known SHA-256");
}

/**
 * @brief Checks the 192.168.0.1:443 vector with UUID 00..0f against a known SHA-256.
 */
static void test_known_vector_lan(void) {
  node_uuid_t uuid;
  node_id_t got;
  node_id_t want;

  fill_uuid(&uuid, 0);
  expect(parse_hex32("560cbcaf67ac4bcd37bfa02d35289305badf4d7557afd8fe9525f6158d6cdbaa", &want),
         "parse LAN vector");
  expect(node_id_generate(ipv4_from_str("192.168.0.1"), 443, &uuid, &got) == 1, "generate 192.168.0.1:443");
  expect(memcmp(got.bytes, want.bytes, NODE_ID_SIZE) == 0,
         "NodeID 192.168.0.1:443 UUID 00..0f matches known SHA-256");
}

/**
 * @brief Generates the NodeID twice with the same inputs and requires equality.
 */
static void test_deterministic(void) {
  node_uuid_t uuid;
  node_id_t a;
  node_id_t b;

  fill_uuid(&uuid, 7);
  expect(node_id_generate(ipv4_from_str("10.0.0.1"), 9000, &uuid, &a) == 1, "generate a");
  expect(node_id_generate(ipv4_from_str("10.0.0.1"), 9000, &uuid, &b) == 1, "generate b");
  expect(memcmp(a.bytes, b.bytes, NODE_ID_SIZE) == 0, "same IP+port+UUID yields the same NodeID");
}

/**
 * @brief Keeps IP and port and changes the UUID; the NodeIDs must differ.
 */
static void test_uuid_changes_id(void) {
  node_uuid_t uuid_a;
  node_uuid_t uuid_b;
  node_id_t a;
  node_id_t b;

  fill_uuid(&uuid_a, 1);
  fill_uuid(&uuid_b, 2);
  expect(node_id_generate(ipv4_from_str("10.0.0.1"), 9000, &uuid_a, &a) == 1, "generate uuid a");
  expect(node_id_generate(ipv4_from_str("10.0.0.1"), 9000, &uuid_b, &b) == 1, "generate uuid b");
  expect(memcmp(a.bytes, b.bytes, NODE_ID_SIZE) != 0, "different UUID yields different NodeID");
}

/**
 * @brief Keeps IP and UUID and changes the port; the NodeIDs must differ.
 */
static void test_port_changes_id(void) {
  node_uuid_t uuid;
  node_id_t a;
  node_id_t b;

  fill_uuid(&uuid, 3);
  expect(node_id_generate(ipv4_from_str("10.0.0.1"), 8000, &uuid, &a) == 1, "generate port 8000");
  expect(node_id_generate(ipv4_from_str("10.0.0.1"), 8001, &uuid, &b) == 1, "generate port 8001");
  expect(memcmp(a.bytes, b.bytes, NODE_ID_SIZE) != 0, "different port yields different NodeID");
}

/**
 * @brief Keeps port and UUID and changes the IP; the NodeIDs must differ.
 */
static void test_ip_changes_id(void) {
  node_uuid_t uuid;
  node_id_t a;
  node_id_t b;

  fill_uuid(&uuid, 4);
  expect(node_id_generate(ipv4_from_str("10.0.0.1"), 8000, &uuid, &a) == 1, "generate .1");
  expect(node_id_generate(ipv4_from_str("10.0.0.2"), 8000, &uuid, &b) == 1, "generate .2");
  expect(memcmp(a.bytes, b.bytes, NODE_ID_SIZE) != 0, "different IP yields different NodeID");
}

/**
 * @brief Requires that a NULL uuid or out makes node_id_generate fail.
 */
static void test_null_args(void) {
  node_uuid_t uuid;
  node_id_t id;

  fill_uuid(&uuid, 0);
  expect(node_id_generate(ipv4_from_str("127.0.0.1"), 80, NULL, &id) == 0, "NULL uuid fails");
  expect(node_id_generate(ipv4_from_str("127.0.0.1"), 80, &uuid, NULL) == 0, "NULL out fails");
}

/**
 * @brief Reads two UUIDs from /dev/urandom and requires them to differ.
 */
static void test_uuid_random(void) {
  node_uuid_t a;
  node_uuid_t b;

  memset(&a, 0, sizeof a);
  memset(&b, 0, sizeof b);
  expect(node_uuid_random(&a) == 1, "urandom a");
  expect(node_uuid_random(&b) == 1, "urandom b");
  expect(memcmp(a.bytes, b.bytes, NODE_UUID_SIZE) != 0, "two random UUIDs differ");
}

/**
 * @brief Generates two NodeIDs on the same IP/port with distinct random UUIDs.
 */
static void test_random_ids_differ(void) {
  node_uuid_t uuid_a;
  node_uuid_t uuid_b;
  node_id_t a;
  node_id_t b;
  uint32_t ip = ipv4_from_str("127.0.0.1");

  expect(node_uuid_random(&uuid_a) == 1, "uuid a");
  expect(node_uuid_random(&uuid_b) == 1, "uuid b");
  expect(node_id_generate(ip, 7000, &uuid_a, &a) == 1, "id a");
  expect(node_id_generate(ip, 7000, &uuid_b, &b) == 1, "id b");
  expect(memcmp(a.bytes, b.bytes, NODE_ID_SIZE) != 0,
         "same IP/port with a distinct random UUID yields a distinct NodeID");
}

/**
 * @brief Requires equality, lexicographic ordering and null pointer handling.
 */
static void test_id_cmp(void) {
  node_id_t a;
  node_id_t b;

  memset(&a, 0, sizeof a);
  memset(&b, 0, sizeof b);
  expect(node_id_cmp(&a, &b) == 0, "equal IDs compare 0");

  b.bytes[0] = 1;
  expect(node_id_cmp(&a, &b) < 0, "00.. less than 01..");
  expect(node_id_cmp(&b, &a) > 0, "01.. greater than 00..");

  a.bytes[0] = 1;
  a.bytes[NODE_ID_SIZE - 1] = 1;
  b.bytes[NODE_ID_SIZE - 1] = 2;
  expect(node_id_cmp(&a, &b) < 0, "last byte breaks the tie lexicographically");

  expect(node_id_cmp(NULL, NULL) == 0, "two nulls compare 0");
  expect(node_id_cmp(NULL, &a) < 0, "null is less than a valid ID");
  expect(node_id_cmp(&a, NULL) > 0, "valid ID is greater than null");
}

/**
 * @brief Super Peer NodeID is SHA256(IP || port), stable and distinct per port.
 */
static void test_endpoint_id(void) {
  node_id_t got;
  node_id_t again;
  node_id_t other;
  node_id_t want_c1;
  node_id_t want_c3;

  expect(parse_hex32("9b14e2b508aa47cc5f2696abc83149340abdca65a6e22c731e4e433e2ea1604f", &want_c1),
         "parse 55101 vector");
  expect(parse_hex32("4da6276c5bd925b472d696005d6a5229b863c17dd9ecac233733c487d52fe748", &want_c3),
         "parse 5101 vector");
  expect(node_id_from_endpoint(ipv4_from_str("127.0.0.1"), 55101, &got) == 1, "endpoint 55101");
  expect(memcmp(got.bytes, want_c1.bytes, NODE_ID_SIZE) == 0, "C1/C2 em 127.0.0.1:55101");
  expect(node_id_from_endpoint(ipv4_from_str("127.0.0.1"), 55101, &again) == 1, "endpoint again");
  expect(memcmp(got.bytes, again.bytes, NODE_ID_SIZE) == 0, "second call repeats the digest");
  expect(node_id_from_endpoint(ipv4_from_str("127.0.0.1"), 5101, &other) == 1, "endpoint 5101");
  expect(memcmp(other.bytes, want_c3.bytes, NODE_ID_SIZE) == 0, "port 5101 has the C3 digest");
  expect(memcmp(got.bytes, other.bytes, NODE_ID_SIZE) != 0, "55101 and 5101 differ");
  expect(node_id_from_endpoint(ipv4_from_str("127.0.0.1"), 55101, NULL) == 0, "NULL out fails");
}

/**
 * @brief Checks 64-char lowercase hex, short buffer and null arguments.
 */
static void test_id_to_hex(void) {
  node_id_t id;
  char hex[NODE_ID_HEX_SIZE];
  char too_small[NODE_ID_HEX_SIZE - 1];

  expect(parse_hex32("a92ddf0e5cc69064169ec0c8d00a9a53824ff98275840966ec6ea42fc775c56e", &id),
         "parse localhost vector for hex");
  expect(node_id_to_hex(&id, hex, sizeof hex) == 1, "to_hex succeeds");
  expect(strlen(hex) == (size_t)(NODE_ID_SIZE * 2), "hex has 64 characters");
  expect(strcmp(hex, "a92ddf0e5cc69064169ec0c8d00a9a53824ff98275840966ec6ea42fc775c56e") == 0,
         "lowercase hex matches the known vector");

  expect(node_id_to_hex(&id, too_small, sizeof too_small) == 0, "short buffer fails");
  expect(node_id_to_hex(NULL, hex, sizeof hex) == 0, "NULL id fails");
  expect(node_id_to_hex(&id, NULL, sizeof hex) == 0, "NULL out fails");
}

/**
 * @brief Runs the NodeID suite and returns the test_report code.
 */
int main(void) {
  test_known_vector_localhost();
  test_known_vector_lan();
  test_deterministic();
  test_uuid_changes_id();
  test_port_changes_id();
  test_ip_changes_id();
  test_null_args();
  test_uuid_random();
  test_random_ids_differ();
  test_id_cmp();
  test_id_to_hex();
  test_endpoint_id();

  return test_report();
}
