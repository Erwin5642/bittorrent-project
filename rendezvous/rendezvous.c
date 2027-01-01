/*
 * rendezvous.c — rendezvous server for Super Peers.
 *
 * Stores the public address (IP seen on the connection + the reported listening port) of each
 * Super Peer that registers and returns the addresses of other Super Peers for the new
 * node to use as bootstrap. Text protocol over TCP: one connection = one command.
 *
 *   REGISTER <port> [ip]    -> OK <ip>:<port> | PEER <ip>:<port> (up to MAX_REPLY) | END
 *   UNREGISTER <port> [ip]  -> OK
 *   LIST                    -> PEER <ip>:<port> (all) | END
 *   PING                    -> PONG
 *   PUNCH <port> [ip]       -> OK <ip>:<port> <ext_ip>:<ext_port> | NODE <ip>:<port> <ext_ip>:<ext_port> | END
 *                              (registers/renews like REGISTER and stores this connection's EXTERNAL address,
 *                               which is where the NAT opened the mapping; returns the other nodes with external address)
 *   WHOAMI                  -> OK <ip>:<port>   (external address of this connection, port included)
 *   PROBE <label>           -> OK <ip>:<port> | PEER <label> <ip>:<port> (other labels) | END
 *                              (hole punching test: stores the observed external address)
 *   error                   -> ERR <reason>
 *
 * REGISTER also renews the registration (TTL). The optional [ip] overrides the IP seen on the connection
 * (useful behind NAT/proxy, when the server sees an address that is of no use to peers).
 *
 * Usage: rendezvous [-p port] [-t ttl_seconds] [-v]
 * The default port is the PORT environment variable (as on deploy platforms) or 7000.
 */
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define MAX_ENTRIES 256
#define MAX_REPLY 3
#define LINE_MAX_LEN 128
#define IO_TIMEOUT_SEC 2

typedef struct {
    uint32_t ip;    /* network byte order */
    uint16_t port;  /* host byte order */
    time_t first;   /* first registration (the oldest are the most stable) */
    time_t seen;    /* last renewal */
    uint32_t obs_ip;    /* external address observed on PUNCH (network byte order), 0 = unknown */
    uint16_t obs_port;  /* external port observed on PUNCH, host byte order */
    int used;
} entry_t;

#define MAX_PROBES 16
#define LABEL_MAX 32
#define PROBE_TTL 120

typedef struct {
    char label[LABEL_MAX];
    uint32_t ip;    /* network byte order */
    uint16_t port;  /* observed external port, host byte order */
    time_t seen;
    int used;
} probe_t;

static probe_t probes[MAX_PROBES];
static entry_t table[MAX_ENTRIES];
static int ttl = 60;
static int verbose;
static volatile sig_atomic_t stop;

static void on_signal(int sig) {
    (void)sig;
    stop = 1;
}

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...) {
    va_list ap;
    char ts[16];
    time_t now = time(NULL);

    strftime(ts, sizeof ts, "%H:%M:%S", localtime(&now));
    fprintf(stderr, "%s [rendezvous] ", ts);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static void expire(time_t now) {
    for (int i = 0; i < MAX_ENTRIES; i++) {
        if (table[i].used && now - table[i].seen > ttl) {
            char ip[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &table[i].ip, ip, sizeof ip);
            logf_("expired %s:%u", ip, table[i].port);
            table[i].used = 0;
        }
    }
}

static entry_t *find(uint32_t ip, uint16_t port) {
    for (int i = 0; i < MAX_ENTRIES; i++)
        if (table[i].used && table[i].ip == ip && table[i].port == port)
            return &table[i];
    return NULL;
}

static int upsert(uint32_t ip, uint16_t port, time_t now) {
    entry_t *e = find(ip, port);

    if (!e) {
        for (int i = 0; i < MAX_ENTRIES && !e; i++)
            if (!table[i].used)
                e = &table[i];
        if (!e)
            return 0;
        e->used = 1;
        e->ip = ip;
        e->port = port;
        e->first = now;
        e->obs_ip = 0;
        e->obs_port = 0;
    }
    e->seen = now;
    return 1;
}

static void put(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void put(int fd, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0)
        (void)!send(fd, buf, (size_t)n, MSG_NOSIGNAL);
}

static void put_peer(int fd, const entry_t *e) {
    char ip[INET_ADDRSTRLEN];

    inet_ntop(AF_INET, &e->ip, ip, sizeof ip);
    put(fd, "PEER %s:%u\n", ip, e->port);
}

static int parse_port(const char *s, uint16_t *out) {
    char *end;
    long v;

    if (!s || !*s)
        return 0;
    v = strtol(s, &end, 10);
    if (*end || v < 1 || v > 65535)
        return 0;
    *out = (uint16_t)v;
    return 1;
}

/* Reads a line (up to \n) with the socket timeout. Returns 0 on failure. */
static int read_line(int fd, char *buf, size_t cap) {
    size_t n = 0;

    while (n + 1 < cap) {
        char c;
        ssize_t r = recv(fd, &c, 1, 0);

        if (r <= 0)
            return 0;
        if (c == '\n')
            break;
        if (c != '\r')
            buf[n++] = c;
    }
    buf[n] = '\0';
    return n > 0;
}

static void handle(int fd, uint32_t peer_ip, uint16_t peer_port) {
    char line[LINE_MAX_LEN], *cmd, *a1, *a2, *save = NULL;
    time_t now = time(NULL);
    uint16_t port;
    uint32_t ip = peer_ip;
    char ipstr[INET_ADDRSTRLEN];

    if (!read_line(fd, line, sizeof line)) {
        put(fd, "ERR empty or too long line\n");
        return;
    }
    expire(now);
    cmd = strtok_r(line, " \t", &save);
    a1 = strtok_r(NULL, " \t", &save);
    a2 = strtok_r(NULL, " \t", &save);

    if (strcmp(cmd, "PING") == 0) {
        put(fd, "PONG\n");
    } else if (strcmp(cmd, "WHOAMI") == 0) {
        inet_ntop(AF_INET, &peer_ip, ipstr, sizeof ipstr);
        put(fd, "OK %s:%u\n", ipstr, peer_port);
    } else if (strcmp(cmd, "PROBE") == 0) {
        probe_t *slot = NULL;

        if (!a1 || strlen(a1) >= LABEL_MAX) {
            put(fd, "ERR invalid label\n");
            return;
        }
        for (int i = 0; i < MAX_PROBES; i++) {
            if (probes[i].used && now - probes[i].seen > PROBE_TTL)
                probes[i].used = 0;
            if (probes[i].used && strcmp(probes[i].label, a1) == 0)
                slot = &probes[i];
        }
        for (int i = 0; i < MAX_PROBES && !slot; i++)
            if (!probes[i].used)
                slot = &probes[i];
        if (!slot) {
            put(fd, "ERR table full\n");
            return;
        }
        snprintf(slot->label, sizeof slot->label, "%s", a1);
        slot->ip = peer_ip;
        slot->port = peer_port;
        slot->seen = now;
        slot->used = 1;
        inet_ntop(AF_INET, &peer_ip, ipstr, sizeof ipstr);
        if (verbose)
            logf_("probe %s = %s:%u", a1, ipstr, peer_port);
        put(fd, "OK %s:%u\n", ipstr, peer_port);
        for (int i = 0; i < MAX_PROBES; i++) {
            if (probes[i].used && &probes[i] != slot) {
                char other[INET_ADDRSTRLEN];

                inet_ntop(AF_INET, &probes[i].ip, other, sizeof other);
                put(fd, "PEER %s %s:%u\n", probes[i].label, other, probes[i].port);
            }
        }
        put(fd, "END\n");
    } else if (strcmp(cmd, "LIST") == 0) {
        for (int i = 0; i < MAX_ENTRIES; i++)
            if (table[i].used)
                put_peer(fd, &table[i]);
        put(fd, "END\n");
    } else if (strcmp(cmd, "PUNCH") == 0) {
        entry_t *me;
        char obs[INET_ADDRSTRLEN];

        if (!parse_port(a1, &port)) {
            put(fd, "ERR invalid port\n");
            return;
        }
        if (a2 && inet_pton(AF_INET, a2, &ip) != 1) {
            put(fd, "ERR invalid ip\n");
            return;
        }
        if (!upsert(ip, port, now) || !(me = find(ip, port))) {
            put(fd, "ERR table full\n");
            return;
        }
        me->obs_ip = peer_ip;
        me->obs_port = peer_port;
        inet_ntop(AF_INET, &ip, ipstr, sizeof ipstr);
        inet_ntop(AF_INET, &peer_ip, obs, sizeof obs);
        if (verbose)
            logf_("punch %s:%u external %s:%u", ipstr, port, obs, peer_port);
        put(fd, "OK %s:%u %s:%u\n", ipstr, port, obs, peer_port);
        for (int i = 0; i < MAX_ENTRIES; i++) {
            const entry_t *e = &table[i];
            char id[INET_ADDRSTRLEN], ext[INET_ADDRSTRLEN];

            if (!e->used || e == me || e->obs_port == 0)
                continue;
            inet_ntop(AF_INET, &e->ip, id, sizeof id);
            inet_ntop(AF_INET, &e->obs_ip, ext, sizeof ext);
            put(fd, "NODE %s:%u %s:%u\n", id, e->port, ext, e->obs_port);
        }
        put(fd, "END\n");
    } else if (strcmp(cmd, "REGISTER") == 0 || strcmp(cmd, "UNREGISTER") == 0) {
        int is_reg = cmd[0] == 'R';

        if (!parse_port(a1, &port)) {
            put(fd, "ERR invalid port\n");
            return;
        }
        if (a2 && inet_pton(AF_INET, a2, &ip) != 1) {
            put(fd, "ERR invalid ip\n");
            return;
        }
        inet_ntop(AF_INET, &ip, ipstr, sizeof ipstr);
        if (!is_reg) {
            entry_t *e = find(ip, port);

            if (e)
                e->used = 0;
            logf_("left %s:%u", ipstr, port);
            put(fd, "OK\n");
            return;
        }
        if (!upsert(ip, port, now)) {
            put(fd, "ERR table full\n");
            return;
        }
        if (verbose)
            logf_("registered %s:%u", ipstr, port);
        put(fd, "OK %s:%u\n", ipstr, port);
        /* Other Super Peers, oldest first (most stable). */
        entry_t *sent[MAX_REPLY] = {0};
        for (int k = 0; k < MAX_REPLY; k++) {
            entry_t *best = NULL;

            for (int i = 0; i < MAX_ENTRIES; i++) {
                entry_t *e = &table[i];
                int dup = 0;

                if (!e->used || (e->ip == ip && e->port == port))
                    continue;
                for (int j = 0; j < k; j++)
                    dup |= sent[j] == e;
                if (!dup && (!best || e->first < best->first))
                    best = e;
            }
            if (!best)
                break;
            sent[k] = best;
            put_peer(fd, best);
        }
        put(fd, "END\n");
    } else {
        put(fd, "ERR unknown command\n");
    }
}

int main(int argc, char **argv) {
    int port = getenv("PORT") ? atoi(getenv("PORT")) : 7000, opt, srv, one = 1;
    struct sockaddr_in addr = {0};
    struct sigaction sa = {0};

    while ((opt = getopt(argc, argv, "p:t:vh")) != -1) {
        switch (opt) {
        case 'p': port = atoi(optarg); break;
        case 't': ttl = atoi(optarg); break;
        case 'v': verbose = 1; break;
        default:
            fprintf(stderr, "usage: %s [-p port] [-t ttl_seconds] [-v]\n", argv[0]);
            return opt == 'h' ? 0 : 2;
        }
    }
    if (port < 1 || port > 65535 || ttl < 1) {
        fprintf(stderr, "invalid port or ttl\n");
        return 2;
    }
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    srv = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(srv, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(srv, 64) < 0) {
        perror("bind/listen");
        return 1;
    }
    logf_("listening on 0.0.0.0:%d (ttl %ds)", port, ttl);

    while (!stop) {
        struct sockaddr_in from;
        socklen_t len = sizeof from;
        struct timeval tv = {IO_TIMEOUT_SEC, 0};
        int fd = accept(srv, (struct sockaddr *)&from, &len);

        if (fd < 0) {
            if (errno == EINTR)
                continue;
            perror("accept");
            break;
        }
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        handle(fd, from.sin_addr.s_addr, ntohs(from.sin_port));
        close(fd);
    }
    close(srv);
    logf_("stopped");
    return 0;
}
