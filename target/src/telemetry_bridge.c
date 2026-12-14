#define _POSIX_C_SOURCE 200809L

#include "telemetry_bridge.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

static void trim_crlf(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
}

int pg_bridge_handle_line(pg_registry_t *reg, const char *line, uint64_t now_ms,
                          char *out_buf, size_t out_size) {
    if (reg == NULL || line == NULL || out_buf == NULL || out_size < 64) {
        return -1;
    }

    char cmd_buf[512];
    if (strlen(line) >= sizeof(cmd_buf)) {
        snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"command too long\"}\n");
        return -1;
    }
    snprintf(cmd_buf, sizeof(cmd_buf), "%s", line);
    trim_crlf(cmd_buf);

    if (cmd_buf[0] == '\0' || strpbrk(cmd_buf, "\n\r")) {
        snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"expected one command\"}\n");
        return -1;
    }
    const char *name_start = strchr(cmd_buf, ' ');
    if (name_start != NULL) {
        name_start++;
        name_start += strspn(name_start, " \t");
        if (strcspn(name_start, " \t") >= PG_NAME_LEN) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"worker name too long\"}\n");
            return -1;
        }
    }

    if (strcmp(cmd_buf, "PING") == 0) {
        snprintf(out_buf, out_size, "{\"ok\":true,\"pong\":true}\n");
        return 0;
    }

    if (strcmp(cmd_buf, "STATUS") == 0) {
        int n = pg_registry_format_json(reg, now_ms, out_buf, out_size - 2);
        if (n < 0) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"snapshot format failed\"}\n");
            return -1;
        }
        out_buf[n] = '\n';
        out_buf[n + 1] = '\0';
        return 0;
    }

    if (strncmp(cmd_buf, "REGISTER ", 9) == 0) {
        char name[PG_NAME_LEN];
        unsigned long long fields[] = {0, 10, 2000};
        size_t name_len = strcspn(name_start, " \t");
        memcpy(name, name_start, name_len);
        name[name_len] = '\0';
        const char *cursor = name_start + name_len;
        for (int i = 0; i < 3 && *cursor; i++) {
            cursor += strspn(cursor, " \t");
            size_t digits = strspn(cursor, "0123456789");
            if (digits == 0 || digits > 10 || (cursor[digits] && !strchr(" \t", cursor[digits]))) break;
            fields[i] = strtoull(cursor, NULL, 10);
            cursor += digits;
        }
        if (!*name || *cursor || fields[0] > INT32_MAX || fields[1] > 255 || fields[2] > UINT32_MAX) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"usage: REGISTER <name> [pid] [prio] [timeout_ms]\"}\n");
            return -1;
        }
        if (pg_registry_register(reg, name, (int32_t)fields[0], (uint32_t)fields[1], fields[2], now_ms) < 0) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"registry full or invalid args\"}\n");
            return -1;
        }
        snprintf(out_buf, out_size, "{\"ok\":true,\"action\":\"REGISTER\",\"worker\":\"%s\"}\n", name);
        return 0;
    }

    if (strncmp(cmd_buf, "BEAT ", 5) == 0) {
        char name[PG_NAME_LEN];
        char note[PG_REASON_LEN];
        note[0] = '\0';
        int parsed = sscanf(cmd_buf + 5, "%31s %63[^\n]", name, note);
        if (parsed < 1) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"usage: BEAT <name> [note]\"}\n");
            return -1;
        }
        int rc = pg_registry_heartbeat(reg, name, now_ms, note[0] ? note : NULL);
        if (rc < 0) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"unknown worker\"}\n");
            return -1;
        }
        snprintf(out_buf, out_size, "{\"ok\":true,\"action\":\"BEAT\",\"worker\":\"%s\",\"suppressed\":%s}\n",
                 name, (rc == 1) ? "true" : "false");
        return 0;
    }

    if (strncmp(cmd_buf, "FAULT ", 6) == 0) {
        char name[PG_NAME_LEN];
        char mode[32];
        if (sscanf(cmd_buf + 6, "%31s %31s", name, mode) != 2) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"usage: FAULT <name> <STALL|DEADLOCK|CPU_STARVE|NONE>\"}\n");
            return -1;
        }
        pg_fault_mode_t f = pg_fault_from_str(mode);
        if (strcmp(mode, "NONE") != 0 && strcmp(mode, "none") != 0 && f == PG_FAULT_NONE) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"unknown fault mode\"}\n");
            return -1;
        }
        if (pg_registry_inject_fault(reg, name, f, now_ms) != 0) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"unknown worker\"}\n");
            return -1;
        }
        snprintf(out_buf, out_size, "{\"ok\":true,\"action\":\"FAULT\",\"worker\":\"%s\",\"fault\":\"%s\"}\n",
                 name, pg_fault_to_str(f));
        return 0;
    }

    if (strncmp(cmd_buf, "RECOVER ", 8) == 0) {
        char name[PG_NAME_LEN];
        if (sscanf(cmd_buf + 8, "%31s", name) != 1) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"usage: RECOVER <name>\"}\n");
            return -1;
        }
        if (pg_registry_recover_worker(reg, name, now_ms) != 0) {
            snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"unknown worker\"}\n");
            return -1;
        }
        snprintf(out_buf, out_size, "{\"ok\":true,\"action\":\"RECOVER\",\"worker\":\"%s\"}\n", name);
        return 0;
    }

    if (strcmp(cmd_buf, "RESET") == 0) {
        pg_registry_reset_counters(reg, now_ms);
        snprintf(out_buf, out_size, "{\"ok\":true,\"action\":\"RESET\"}\n");
        return 0;
    }

    snprintf(out_buf, out_size, "{\"ok\":false,\"error\":\"unknown command\"}\n");
    return -1;
}

#define PG_MAX_BRIDGE_CLIENTS 32

typedef struct pg_client_slot {
    int fd;
    char in_buf[1024];
    size_t used;
} pg_client_slot_t;

static int process_client_read(pg_registry_t *reg, pg_client_slot_t *slot) {
    char out_buf[16384];
    ssize_t n = recv(slot->fd, slot->in_buf + slot->used,
                     sizeof(slot->in_buf) - 1 - slot->used, 0);
    if (n <= 0 || memchr(slot->in_buf + slot->used, '\0', (size_t)n)) {
        return -1;
    }
    slot->used += (size_t)n;
    slot->in_buf[slot->used] = '\0';

    char *line_start = slot->in_buf;
    char *nl = NULL;
    while ((nl = strchr(line_start, '\n')) != NULL) {
        *nl = '\0';
        pg_bridge_handle_line(reg, line_start, pg_monotonic_ms(), out_buf, sizeof(out_buf));
        size_t out_len = strlen(out_buf);
        size_t sent = 0;
        while (sent < out_len) {
            ssize_t w = send(slot->fd, out_buf + sent, out_len - sent, 0);
            if (w <= 0) {
                return -1;
            }
            sent += (size_t)w;
        }
        line_start = nl + 1;
    }

    size_t rem = strlen(line_start);
    if (rem > 0 && line_start != slot->in_buf) {
        memmove(slot->in_buf, line_start, rem);
    }
    slot->used = rem;
    if (slot->used >= sizeof(slot->in_buf) - 1) {
        return -1;
    }
    return 0;
}

static void *bridge_thread_fn(void *arg) {
    pg_bridge_t *bridge = (pg_bridge_t *)arg;
    pg_client_slot_t *clients = bridge->clients;
    for (int i = 0; i < PG_MAX_BRIDGE_CLIENTS; i++) {
        clients[i].fd = -1;
        clients[i].used = 0;
    }

    while (bridge->running) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(bridge->listen_fd, &rfds);
        int max_fd = bridge->listen_fd;

        for (int i = 0; i < PG_MAX_BRIDGE_CLIENTS; i++) {
            if (clients[i].fd >= 0) {
                FD_SET(clients[i].fd, &rfds);
                if (clients[i].fd > max_fd) {
                    max_fd = clients[i].fd;
                }
            }
        }

        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 100000;

        int rc = select(max_fd + 1, &rfds, NULL, NULL, &tv);
        if (rc <= 0) {
            continue;
        }

        if (FD_ISSET(bridge->listen_fd, &rfds)) {
            struct sockaddr_in peer;
            socklen_t peer_len = sizeof(peer);
            int client_fd = accept(bridge->listen_fd, (struct sockaddr *)&peer, &peer_len);
            if (client_fd >= 0) {
                /* A slow inspector must never block all heartbeat senders. */
                if (client_fd >= FD_SETSIZE || fcntl(client_fd, F_SETFL, O_NONBLOCK) == -1) {
                    close(client_fd);
                    continue;
                }
                int placed = 0;
                for (int i = 0; i < PG_MAX_BRIDGE_CLIENTS; i++) {
                    if (clients[i].fd < 0) {
                        clients[i].fd = client_fd;
                        clients[i].used = 0;
                        placed = 1;
                        break;
                    }
                }
                if (!placed) {
                    close(client_fd);
                }
            }
        }

        for (int i = 0; i < PG_MAX_BRIDGE_CLIENTS; i++) {
            if (clients[i].fd >= 0 && FD_ISSET(clients[i].fd, &rfds)) {
                if (process_client_read(bridge->registry, &clients[i]) != 0) {
                    close(clients[i].fd);
                    clients[i].fd = -1;
                    clients[i].used = 0;
                }
            }
        }
    }

    for (int i = 0; i < PG_MAX_BRIDGE_CLIENTS; i++) {
        if (clients[i].fd >= 0) {
            close(clients[i].fd);
            clients[i].fd = -1;
        }
    }
    return NULL;
}

int pg_bridge_start(pg_bridge_t *bridge, pg_registry_t *reg, uint16_t port) {
    if (bridge == NULL || reg == NULL) {
        return -1;
    }
    memset(bridge, 0, sizeof(*bridge));
    bridge->registry = reg;
    bridge->port = port;
    bridge->listen_fd = -1;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    if (fd >= FD_SETSIZE || listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }

    bridge->clients = calloc(PG_MAX_BRIDGE_CLIENTS, sizeof(pg_client_slot_t));
    if (bridge->clients == NULL) {
        close(fd);
        return -1;
    }
    bridge->listen_fd = fd;
    atomic_init(&bridge->running, 1);
    if (pthread_create(&bridge->thread, NULL, bridge_thread_fn, bridge) != 0) {
        bridge->running = 0;
        free(bridge->clients);
        bridge->clients = NULL;
        close(fd);
        bridge->listen_fd = -1;
        return -1;
    }
    return 0;
}

void pg_bridge_stop(pg_bridge_t *bridge) {
    if (bridge == NULL) {
        return;
    }
    if (bridge->running) {
        bridge->running = 0;
        pthread_join(bridge->thread, NULL);
        free(bridge->clients);
        bridge->clients = NULL;
    }
    if (bridge->listen_fd >= 0) {
        close(bridge->listen_fd);
        bridge->listen_fd = -1;
    }
}
