#ifndef NETWORK_H
#define NETWORK_H

#include<stdint.h>

/**
 * @file network.h
 * @brief IPv4/TCP socket layer and stream I/O.
 *
 * Minimal API used by @c peer and @c superpeer so they do not call
 * @c socket / @c bind / @c listen / @c accept / @c connect / @c send / @c recv
 * directly. Message framing (header + payload) lives in protocol.h;
 * this layer only transports bytes.
 */

/** Socket or I/O error. */
#define NET_ERROR -1
/** Operation completed successfully. */
#define NET_OK 0
/** Connection closed by the remote peer (EOF on @c recv). */
#define NET_CLOSED 1
/** Payload CRC32 mismatch; the message was discarded. */
#define NET_CORRUPTED_MSG 2

/**
 * @brief Opens a passive (server) TCP socket.
 *
 * Creates the socket, applies @c SO_REUSEADDR, binds to @c INADDR_ANY
 * (all interfaces) and calls @c listen with backlog 128.
 * @param port TCP port, host byte order.
 * @return Listening fd, or @c -1 on error.
 * @note The @c bind ignores the IP from the @c .conf in CP1; it listens on all interfaces.
 */
int net_listen(uint16_t port);

/**
 * @brief Connects to an IPv4 host (client).
 * @param host_addr IPv4 in dotted-decimal notation (e.g. "127.0.0.1").
 * @param port TCP port, host byte order.
 * @return Connected fd, or @c -1 on error.
 */
int net_connect(const char* host_addr, uint16_t port);

/**
 * @brief Connects to an IPv4 host with a deadline for the TCP handshake.
 *
 * The socket is returned in blocking mode, as in @c net_connect. A destination
 * that does not respond (stopped process, cut network) no longer holds the
 * caller for the full kernel timeout.
 * @param host_addr IPv4 in dotted-decimal notation.
 * @param port TCP port, host byte order.
 * @param timeout_ms Connect deadline in milliseconds. Zero or negative falls back to @c net_connect.
 * @return Connected fd, or @c -1 on error or timeout.
 */
int net_connect_timeout(const char* host_addr, uint16_t port, int timeout_ms);

/**
 * @brief Sets the @c send and @c recv deadline of a connected socket.
 *
 * When the deadline passes without progress, @c send_all and @c recv_all
 * return @c NET_ERROR instead of blocking.
 * @param fd Connected socket.
 * @param timeout_ms Deadline in milliseconds. Zero removes the deadline.
 * @return 0 on success, @c -1 on error.
 */
int net_set_timeout(int fd, int timeout_ms);

/**
 * @brief Accepts a pending connection on a listening socket.
 * @param listen_fd fd returned by @c net_listen.
 * @param out_addr Receives the remote address; the caller allocates.
 * @return fd of the accepted connection, or @c -1 on error.
 */
int net_accept(int listen_fd, struct sockaddr_in* out_addr);

/**
 * @brief Closes a socket.
 * @param fd fd to close.
 * @return 0 on success, @c -1 on error.
 */
int net_close(int fd);

/**
 * @brief Sends all @p buf_size bytes, handling partial @c send.
 *
 * Retries the call if it is interrupted by a signal (@c EINTR). Uses
 * @c MSG_NOSIGNAL so that a closed peer yields @c EPIPE instead of
 * terminating the process with @c SIGPIPE.
 * @param fd Connected socket.
 * @param buffer Bytes to send.
 * @param buf_size Number of bytes.
 * @return @c NET_OK if everything was sent, @c NET_ERROR on error.
 */
int send_all(int fd, const uint8_t* buffer, uint32_t buf_size);

/**
 * @brief Receives exactly @p buf_size bytes, handling partial @c recv.
 *
 * Retries the call if it is interrupted by a signal (@c EINTR).
 * @param fd Connected socket.
 * @param buffer Destination; the caller allocates at least @p buf_size bytes.
 * @param buf_size Exact number of bytes to read.
 * @return @c NET_OK if everything was read, @c NET_CLOSED if the remote closed, @c NET_ERROR on error.
 */
int recv_all(int fd, uint8_t* buffer, uint32_t buf_size);

#endif
