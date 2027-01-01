#ifndef CHORD_H
#define CHORD_H

#include "common/node.h"

#include <pthread.h>
#include <stdint.h>

/**
 * @file chord.h
 * @brief Super Peer Chord ring: successor, predecessor, and finger table.
 *
 * This module holds the ring and the identifier arithmetic. The maintenance
 * thread and the RPCs between Super Peers build on top of this base.
 * The lock protects memory only: whoever opens a socket copies the target
 * and releases the lock first.
 */

/** Identifier bits. One finger table entry per bit. */
#define CHORD_M 256

/** Successors kept beyond the immediate one, to survive a node failure. */
#define CHORD_R 3

/**
 * @brief Ring node, with the address used to open the connection.
 */
typedef struct {
  node_id_t id;   /**< Identifier on the ring. */
  uint32_t ipv4;  /**< Advertised IPv4, network byte order. */
  uint16_t port;  /**< TCP port, host byte order. */
  int valid;      /**< 1 if the entry is filled. */
} chord_node_t;

/**
 * @brief Local ring state.
 *
 * On a lone node, @c successors[0] is the node itself and @c predecessor.valid is 0.
 * @c fingers[i] holds @c successor(self + 2^i). @c fingers[0] is the immediate
 * successor.
 */
typedef struct {
  chord_node_t self;                     /**< This node. */
  chord_node_t predecessor;              /**< Previous node. @c valid 0 if empty. */
  chord_node_t successors[CHORD_R];      /**< @c [0] is the immediate successor. */
  chord_node_t fingers[CHORD_M];         /**< Shortcuts. Index 0 repeats the successor. */
  pthread_mutex_t lock;                  /**< Protects this state. */
} chord_t;

/**
 * @brief Zeroes the ring and creates the lock.
 * @param chord State; the caller allocates.
 * @return 1 on success, 0 if @p chord is null or the lock fails.
 */
int chord_init(chord_t *chord);

/**
 * @brief Destroys the lock created by @c chord_init.
 * @param chord Already-initialized state. Null is ignored.
 */
void chord_shutdown(chord_t *chord);

/**
 * @brief Forms a one-node ring: the successor is the node itself, with no predecessor.
 * @param chord State already passed through @c chord_init.
 * @param self Identifier of this Super Peer.
 * @param ipv4 Advertised IPv4, network byte order.
 * @param port TCP port, host byte order.
 * @return 1 on success, 0 if any required argument is null.
 * @note All 256 finger table entries point to the node itself.
 */
int chord_create(chord_t *chord, const node_id_t *self, uint32_t ipv4, uint16_t port);

/**
 * @brief Computes @c id + 2^exp modulo 2^256.
 * @param id Source identifier.
 * @param exp Exponent from 0 to @c CHORD_M - 1. It is the finger table index.
 * @param out Receives the result; the caller allocates.
 * @return 1 on success, 0 if any pointer is null or @p exp is out of range.
 */
int chord_id_add_pow2(const node_id_t *id, unsigned exp, node_id_t *out);

/**
 * @brief Tells whether @p id is in the open interval @c (start, end) of the ring.
 * @param start Start endpoint, excluded.
 * @param end End endpoint, excluded.
 * @param id Queried identifier.
 * @return 1 if inside, 0 if outside or if any pointer is null.
 * @note With @p start equal to @p end the interval is the whole ring.
 */
int chord_in_open(const node_id_t *start, const node_id_t *end, const node_id_t *id);

/**
 * @brief Tells whether @p id is in the interval @c (start, end] of the ring.
 * @param start Start endpoint, excluded.
 * @param end End endpoint, included.
 * @param id Queried identifier.
 * @return 1 if inside, 0 if outside or if any pointer is null.
 * @note With @p start equal to @p end the interval is the whole ring. This is the
 *       case of a lone node, whose successor is itself.
 */
int chord_in_half_open(const node_id_t *start, const node_id_t *end, const node_id_t *id);

/**
 * @brief Returns the highest-index finger that is still before @p key.
 * @param chord Ring already created.
 * @param key Identifier being looked up.
 * @param out Receives the chosen node. If no finger qualifies, receives @c self.
 * @return 1 on success, 0 if any pointer is null.
 */
int chord_closest_preceding(chord_t *chord, const node_id_t *key, chord_node_t *out);

/**
 * @brief Adopts @p candidate as predecessor when it is the closest.
 * @param chord Ring already created.
 * @param candidate Node that sent the notification. Ignored if it is the node itself.
 * @return 1 on success, 0 if @p chord or @p candidate is null or invalid.
 * @note Adopts when there is no predecessor, or when the candidate is in
 *       @c (predecessor, self).
 */
int chord_apply_notify(chord_t *chord, const chord_node_t *candidate);

/**
 * @brief Removes @p id from the predecessor, the successor list, and the finger table.
 * @param chord Ring already created.
 * @param id Identifier that stopped responding. The node itself is ignored.
 * @return 1 on success, 0 if any pointer is null.
 * @note If the successor list empties, the successor reverts to the node itself.
 *       Fingers that pointed to @p id now point to the new successor.
 */
int chord_drop_node(chord_t *chord, const node_id_t *id);

/**
 * @brief Clears the predecessor.
 * @param chord Ring already created.
 * @return 1 on success, 0 if @p chord is null.
 * @note Does not touch the successor list or the finger table.
 */
int chord_clear_predecessor(chord_t *chord);

/**
 * @brief One lookup step: either the successor of the key, or the closest finger before it.
 * @param chord Ring already created.
 * @param key Identifier being looked up.
 * @param done Receives 1 if @p out is the successor of @p key, 0 if it is just the next hop.
 * @param out Receives the node. The caller allocates.
 * @return 1 on success, 0 if any pointer is null or the ring has no successor yet.
 */
int chord_lookup_step(chord_t *chord, const node_id_t *key, int *done, chord_node_t *out);

/**
 * @brief Copies the predecessor.
 * @param chord Ring already created.
 * @param out Receives the entry. @c valid is 0 when there is no predecessor.
 * @return 1 on success, 0 if any pointer is null.
 */
int chord_copy_predecessor(chord_t *chord, chord_node_t *out);

/**
 * @brief Copies the valid successors, in list order.
 * @param chord Ring already created.
 * @param out Destination; the caller allocates @p cap entries.
 * @param cap Capacity of @p out.
 * @param count Receives how many were copied.
 * @return 1 on success, 0 if any pointer is null or @p cap is 0.
 */
int chord_copy_successors(chord_t *chord, chord_node_t *out, unsigned cap, unsigned *count);

/**
 * @brief Replaces the successor list and aligns @c fingers[0] with the first one.
 * @param chord Ring already created.
 * @param list Nodes in order. @c [0] is the immediate successor.
 * @param count Number of entries in @p list, from 1 to @c CHORD_R.
 * @param changed Receives 1 if the identifier of the immediate successor changed. May be null.
 * @return 1 on success, 0 if the list is null, empty, or larger than @c CHORD_R.
 * @note Does not touch the predecessor. Higher-index fingers stay as they were.
 */
int chord_install_successors(chord_t *chord, const chord_node_t *list, unsigned count, int *changed);

/**
 * @brief Stores the node responsible for @c self + 2^index in the finger table.
 * @param chord Ring already created.
 * @param index Index from 0 to @c CHORD_M - 1. 0 is the immediate successor.
 * @param node Node that now occupies this entry.
 * @param changed Receives 1 if the identifier of the entry changed. May be null.
 * @return 1 on success, 0 if the index or the node is invalid.
 * @note Does not change the successor list or the other fingers.
 */
int chord_set_finger(chord_t *chord, unsigned index, const chord_node_t *node, int *changed);

#endif
