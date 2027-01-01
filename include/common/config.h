#ifndef CONFIG_H
#define CONFIG_H

#include "node.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @file config.h
 * @brief Parser for .conf files (`key=value` or CSV roster) and local node configuration.
 */

/** Maximum number of bootstrap Super Peers. */
#define CONFIG_BOOTSTRAP_MAX 8

/** Maximum length of a .conf line, including the NUL. */
#define CONFIG_LINE_MAX 256

/**
 * @brief IP+port address of a bootstrap Super Peer.
 */
typedef struct {
  uint32_t ipv4; /**< IPv4, network byte order. */
  uint16_t port; /**< TCP port, host byte order. */
} node_endpoint_t;

/**
 * @brief Local configuration read from the .conf file.
 *
 * Keys: `ip`, `port`, `type` (required) and `bootstrap` (optional).
 */
typedef struct {
  uint32_t ipv4; /**< Advertised IPv4, network byte order. */
  uint16_t port; /**< TCP port, host byte order. */
  node_type_t node_type; /**< PEER or SUPERPEER. */
  node_endpoint_t bootstrap[CONFIG_BOOTSTRAP_MAX]; /**< Initial Super Peers. */
  int bootstrap_count; /**< Number of valid entries in @c bootstrap. */
} node_config_t;

/**
 * @brief Loads a `key=value` file into @p out.
 * @param path Path of the .conf (e.g. `config/sp1.conf`).
 * @param out Destination; the caller allocates.
 * @return 1 on success, 0 if the file or any field is invalid.
 * @note `ip` is the advertised address (NodeID), not the bind address of `net_listen`.
 *       Empty or missing `bootstrap` = first Super Peer of the overlay.
 */
int node_config_load(const char *path, node_config_t *out);

/** Ceiling on `superpeer` lines read by @c node_roster_priorities. */
#define CONFIG_ROSTER_MAX 64

/**
 * @brief Priority of a Super Peer in the roster, from the `priority` column (CP4).
 */
typedef struct {
  uint32_t ipv4;     /**< IPv4, network byte order. */
  uint16_t port;     /**< TCP port, host byte order. */
  uint32_t priority; /**< `priority` column; the highest wins the Bully election. */
} node_priority_t;

/**
 * @brief Reads the `priority` column of all `superpeer` lines in the roster.
 *
 * Same validation as @c node_roster_load. `peer` lines are skipped.
 * @param path Path of the roster.
 * @param out Destination; the caller allocates @p cap entries.
 * @param cap Capacity of @p out. More `superpeer` lines than this fails.
 * @param count Number of entries filled.
 * @return 1 on success, 0 if the file or any line is invalid.
 */
int node_roster_priorities(const char *path, node_priority_t *out, size_t cap, size_t *count);

/**
 * @brief Loads the node's own line from a CSV roster.
 *
 * Each line is `name,type,ip,port,id,priority`. The line whose port is
 * @p self_port fills @p out and @p name. The bootstrap is the first
 * `superpeer` line of the file when it is not the node itself; if it is, the
 * bootstrap is left empty.
 * @param path Path of the roster.
 * @param self_port Port of this process, used to pick the line. 0 fails.
 * @param out Config destination; the caller allocates.
 * @param name Logical name of the chosen line. The caller allocates.
 * @param name_cap Capacity of @p name, including the NUL.
 * @return 1 on success, 0 if the file, the port, or any field is invalid.
 * @note The `id` and `priority` columns are checked and do not feed into the NodeID.
 */
int node_roster_load(const char *path, uint16_t self_port, node_config_t *out, char *name,
                     size_t name_cap);

#endif
