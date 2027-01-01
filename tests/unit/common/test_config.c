#include "common/config.h"
#include "utils/test_utils.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/**
 * @file test_config.c
 * @brief Unit tests for the .conf file parser.
 */

/** Fixed path in the workspace; each test overwrites it and unlinks it. */
#define TEST_CONF_PATH "obj/test-config.conf"

/**
 * @brief Writes @p contents to TEST_CONF_PATH.
 * @return 1 on success, 0 if fopen/fwrite fails.
 */
static int write_temp_conf(const char *contents) {
  FILE *fp;
  size_t n;

  fp = fopen(TEST_CONF_PATH, "w");
  if (!fp) {
    return 0;
  }
  n = strlen(contents);
  if (fwrite(contents, 1, n, fp) != n) {
    fclose(fp);
    unlink(TEST_CONF_PATH);
    return 0;
  }
  fclose(fp);
  return 1;
}

/**
 * @brief Converts a dotted-quad to network byte order.
 */
static uint32_t ipv4_from_str(const char *s) {
  uint32_t addr;

  if (inet_pton(AF_INET, s, &addr) != 1) {
    return 0;
  }
  return addr;
}

/**
 * @brief Loads a Super Peer with one bootstrap and checks ip/port/type.
 */
static void test_load_superpeer_with_bootstrap(void) {
  node_config_t cfg;

  expect(write_temp_conf("ip=127.0.0.1\n"
                         "port=8080\n"
                         "type=superpeer\n"
                         "bootstrap=192.168.0.1:9000\n"),
         "writes superpeer conf");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 1, "superpeer load succeeds");
  expect(cfg.ipv4 == ipv4_from_str("127.0.0.1"), "advertised ip");
  expect(cfg.port == 8080, "port 8080");
  expect(cfg.node_type == SUPERPEER, "superpeer type");
  expect(cfg.bootstrap_count == 1, "one bootstrap");
  expect(cfg.bootstrap[0].ipv4 == ipv4_from_str("192.168.0.1"), "bootstrap ip");
  expect(cfg.bootstrap[0].port == 9000, "bootstrap port");
  unlink(TEST_CONF_PATH);
}

/**
 * @brief A peer without a bootstrap key must end up with an empty list.
 */
static void test_load_peer_without_bootstrap(void) {
  node_config_t cfg;

  expect(write_temp_conf("ip=10.0.0.2\n"
                         "port=7000\n"
                         "type=peer\n"),
         "writes peer conf");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 1, "peer load succeeds");
  expect(cfg.node_type == PEER, "peer type");
  expect(cfg.port == 7000, "port 7000");
  expect(cfg.bootstrap_count == 0, "no bootstrap");
  unlink(TEST_CONF_PATH);
}

/**
 * @brief Empty `bootstrap=` and comments/whitespace do not break parsing.
 */
static void test_comments_whitespace_empty_bootstrap(void) {
  node_config_t cfg;

  expect(write_temp_conf("# overlay local\n"
                         "\n"
                         "  ip = 127.0.0.1  \n"
                         "port = 1\n"
                         "type=superpeer\n"
                         "bootstrap=\n"),
         "writes conf with comments");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 1, "load with whitespace succeeds");
  expect(cfg.port == 1, "minimum port");
  expect(cfg.bootstrap_count == 0, "empty bootstrap");
  unlink(TEST_CONF_PATH);
}

/**
 * @brief Several bootstrap Super Peers separated by commas.
 */
static void test_bootstrap_list(void) {
  node_config_t cfg;

  expect(write_temp_conf("ip=127.0.0.1\n"
                         "port=8080\n"
                         "type=superpeer\n"
                         "bootstrap=10.0.0.1:8000, 10.0.0.2:8001\n"),
         "writes conf with list");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 1, "list load succeeds");
  expect(cfg.bootstrap_count == 2, "two bootstraps");
  expect(cfg.bootstrap[0].port == 8000, "first port");
  expect(cfg.bootstrap[1].ipv4 == ipv4_from_str("10.0.0.2"), "second ip");
  unlink(TEST_CONF_PATH);
}

/**
 * @brief ip, port and type are required.
 */
static void test_missing_required(void) {
  node_config_t cfg;

  expect(write_temp_conf("port=8080\ntype=peer\n"), "no ip");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails without ip");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("ip=127.0.0.1\ntype=peer\n"), "no port");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails without port");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("ip=127.0.0.1\nport=8080\n"), "no type");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails without type");
  unlink(TEST_CONF_PATH);
}

/**
 * @brief Invalid values and unknown keys make load fail.
 */
static void test_invalid_fields(void) {
  node_config_t cfg;

  expect(write_temp_conf("ip=999.0.0.1\nport=8080\ntype=peer\n"), "bad ip");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails on invalid ip");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("ip=127.0.0.1\nport=0\ntype=peer\n"), "port 0");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails on port 0");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("ip=127.0.0.1\nport=65536\ntype=peer\n"), "port too high");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails on port 65536");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("ip=127.0.0.1\nport=8080\ntype=tracker\n"), "bad type");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails on invalid type");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("ip=127.0.0.1\nport=8080\ntype=peer\nfoo=bar\n"), "extra key");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails on unknown key");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("ip=127.0.0.1\nip=10.0.0.1\nport=8080\ntype=peer\n"), "duplicate ip");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails on duplicate key");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("ip=127.0.0.1\nport=8080\ntype=superpeer\nbootstrap=127.0.0.1\n"),
         "bootstrap without port");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "fails on malformed bootstrap");
  unlink(TEST_CONF_PATH);
}

static const char *ROSTER = "# roster\n"
                             "\n"
                             "SP1,superpeer,127.0.0.1,5101,00000001,1\n"
                             "SP2,superpeer,127.0.0.1,5102,00000002,2\n"
                             "SP3,superpeer,127.0.0.1,5103,00000003,3\n";

/**
 * @brief The first roster line creates the ring; the others join through it.
 */
static void test_roster_bootstrap(void) {
  node_config_t cfg;
  char name[16];

  expect(write_temp_conf(ROSTER), "writes roster");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 0, "key=value parser rejects the CSV");

  expect(node_roster_load(TEST_CONF_PATH, 5101, &cfg, name, sizeof name) == 1, "SP1 loads");
  expect(strcmp(name, "SP1") == 0, "SP1 name");
  expect(cfg.port == 5101, "port 5101");
  expect(cfg.ipv4 == ipv4_from_str("127.0.0.1"), "SP1 ip");
  expect(cfg.node_type == SUPERPEER, "SP1 is a superpeer");
  expect(cfg.bootstrap_count == 0, "SP1 has no bootstrap");

  expect(node_roster_load(TEST_CONF_PATH, 5103, &cfg, name, sizeof name) == 1, "SP3 loads");
  expect(strcmp(name, "SP3") == 0, "SP3 name");
  expect(cfg.bootstrap_count == 1, "SP3 tem one bootstrap");
  expect(cfg.bootstrap[0].port == 5101, "bootstrap is port 5101");
  expect(cfg.bootstrap[0].ipv4 == ipv4_from_str("127.0.0.1"), "bootstrap on loopback");
  unlink(TEST_CONF_PATH);
}

/**
 * @brief Missing port, short line, duplicate port and null pointers fail.
 */
static void test_roster_rejects(void) {
  node_config_t cfg;
  char name[16];
  char tiny[2];

  expect(node_roster_load(NULL, 5101, &cfg, name, sizeof name) == 0, "NULL path fails");
  expect(node_roster_load("/tmp/does-not-exist-bt-roster", 5101, &cfg, name, sizeof name) == 0,
         "missing roster fails");
  expect(write_temp_conf(ROSTER), "rewrites roster");
  expect(node_roster_load(TEST_CONF_PATH, 0, &cfg, name, sizeof name) == 0, "port 0 fails");
  expect(node_roster_load(TEST_CONF_PATH, 5101, NULL, name, sizeof name) == 0, "NULL out fails");
  expect(node_roster_load(TEST_CONF_PATH, 9999, &cfg, name, sizeof name) == 0, "absent port fails");
  expect(node_roster_load(TEST_CONF_PATH, 5101, &cfg, tiny, sizeof tiny) == 0, "name does not fit");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("SP1,superpeer,127.0.0.1,5101,00000001\n"), "short line");
  expect(node_roster_load(TEST_CONF_PATH, 5101, &cfg, name, sizeof name) == 0, "missing column fails");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("SP1,superpeer,127.0.0.1,5101,00000001,1\n"
                         "SPX,superpeer,127.0.0.1,5101,00000009,9\n"),
         "duplicate port");
  expect(node_roster_load(TEST_CONF_PATH, 5101, &cfg, name, sizeof name) == 0, "repeated port fails");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("ip=127.0.0.1\nport=55101\ntype=superpeer\nbootstrap=\n"), "C1 conf");
  expect(node_roster_load(TEST_CONF_PATH, 55101, &cfg, name, sizeof name) == 0,
         "key=value is not a roster");
  expect(node_config_load(TEST_CONF_PATH, &cfg) == 1, "the same file still works with the old parser");
  expect(cfg.port == 55101, "C1 port preserved");
  expect(cfg.bootstrap_count == 0, "C1 empty bootstrap");
  unlink(TEST_CONF_PATH);
}

/**
 * @brief Nonexistent path and null pointers fail.
 */
static void test_null_and_missing_file(void) {
  node_config_t cfg;

  expect(node_config_load(NULL, &cfg) == 0, "NULL path fails");
  expect(node_config_load("/tmp/does-not-exist-bt-conf", NULL) == 0, "NULL out fails");
  expect(node_config_load("/tmp/does-not-exist-bt-conf", &cfg) == 0, "missing file fails");
}

/**
 * @brief Runs the config suite and returns the test_report code.
 */
/**
 * @brief The `priority` column of each Super Peer arrives with IP and port (CP4).
 */
static void test_roster_priorities(void) {
  node_priority_t prio[CONFIG_ROSTER_MAX];
  node_priority_t tiny[2];
  size_t count = 99;

  expect(write_temp_conf(ROSTER), "writes roster");
  expect(node_roster_priorities(TEST_CONF_PATH, prio, CONFIG_ROSTER_MAX, &count) == 1,
         "priorities load");
  expect(count == 3, "three superpeers");
  expect(prio[0].port == 5101 && prio[0].priority == 1, "SP1 priority 1");
  expect(prio[2].port == 5103 && prio[2].priority == 3, "SP3 priority 3");
  expect(prio[1].ipv4 == ipv4_from_str("127.0.0.1"), "ip in network byte order");
  expect(node_roster_priorities(TEST_CONF_PATH, tiny, 2, &count) == 0, "short capacity fails");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("P1,peer,127.0.0.1,6001,0000000a,9\n"
                         "SP1,superpeer,127.0.0.1,5101,00000001,4\n"),
         "roster with peer");
  expect(node_roster_priorities(TEST_CONF_PATH, prio, CONFIG_ROSTER_MAX, &count) == 1 &&
             count == 1 && prio[0].priority == 4,
         "peer line is left out");
  unlink(TEST_CONF_PATH);

  expect(write_temp_conf("SP1,superpeer,127.0.0.1,5101,00000001,x\n"), "invalid priority");
  expect(node_roster_priorities(TEST_CONF_PATH, prio, CONFIG_ROSTER_MAX, &count) == 0,
         "non-numeric priority fails");
  unlink(TEST_CONF_PATH);
  expect(node_roster_priorities(NULL, prio, CONFIG_ROSTER_MAX, &count) == 0, "NULL path fails");
}

int main(void) {
  test_load_superpeer_with_bootstrap();
  test_load_peer_without_bootstrap();
  test_comments_whitespace_empty_bootstrap();
  test_bootstrap_list();
  test_missing_required();
  test_invalid_fields();
  test_null_and_missing_file();
  test_roster_bootstrap();
  test_roster_rejects();
  test_roster_priorities();
  return test_report();
}
