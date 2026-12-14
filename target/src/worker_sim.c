#define _POSIX_C_SOURCE 200809L

#include "pulseguard_protocol.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    const char *name;
    uint32_t priority;
    uint64_t timeout_ms;
    uint64_t period_ms;
    uint64_t next_beat_ms;
} sim_worker_spec_t;

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static int tcp_connect_host(const char *host, uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) <= 0) {
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_cmd(int fd, int is_socket, const char *cmd) {
    size_t len = strlen(cmd);
    ssize_t w = write(fd, cmd, len);
    if (w != (ssize_t)len) {
        return -1;
    }
    if (is_socket) {
        char resp[1024];
        size_t used = 0;
        while (used < sizeof(resp) - 1) {
            ssize_t r = recv(fd, resp + used, sizeof(resp) - 1 - used, 0);
            if (r <= 0) return -1;
            used += (size_t)r;
            if (resp[used - 1] == '\n') break;
        }
        resp[used] = '\0';
        if (resp[used - 1] != '\n' || strncmp(resp, "{\"ok\":true,", 11) != 0) {
            return -1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    uint16_t port = PG_DEFAULT_BRIDGE_PORT;
    int force_tcp = 0;
    int duration_sec = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
            host = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--tcp") == 0) {
            force_tcp = 1;
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            duration_sec = atoi(argv[++i]);
        }
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    int fd = -1;
    int is_socket = 0;

#ifdef __QNXNTO__
    if (!force_tcp) {
        fd = open(PG_DEVICE_PATH, O_WRONLY);
    }
#endif
    (void)force_tcp;
    if (fd < 0) {
        fd = tcp_connect_host(host, port);
        is_socket = 1;
    }
    if (fd < 0) {
        fprintf(stderr, "worker_sim: unable to connect to %s or %s:%u\n", PG_DEVICE_PATH, host, port);
        return EXIT_FAILURE;
    }

    sim_worker_spec_t specs[] = {
        {"nav_planner",   24, 1500, 450, 0},
        {"lidar_ingest",  22, 1200, 350, 0},
        {"can_gateway",   18, 2000, 600, 0},
        {"telemetry_tx",  12, 2500, 750, 0}
    };
    const size_t count = sizeof(specs) / sizeof(specs[0]);
    int32_t self_pid = (int32_t)getpid();
    uint64_t start_ms = monotonic_ms();

    for (size_t i = 0; i < count; i++) {
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "REGISTER %s %d %u %llu\n",
                 specs[i].name, self_pid, specs[i].priority,
                 (unsigned long long)specs[i].timeout_ms);
        if (send_cmd(fd, is_socket, cmd) != 0) {
            fprintf(stderr, "worker_sim: failed registering %s\n", specs[i].name);
            close(fd);
            return EXIT_FAILURE;
        }
        specs[i].next_beat_ms = start_ms;
    }

    printf("worker_sim: registered %zu embedded workers via %s\n",
           count, is_socket ? "TCP bridge" : PG_DEVICE_PATH);
    fflush(stdout);

    while (!g_stop) {
        uint64_t now = monotonic_ms();
        if (duration_sec > 0 && (now - start_ms) >= (uint64_t)duration_sec * 1000ULL) {
            break;
        }
        for (size_t i = 0; i < count; i++) {
            if (now >= specs[i].next_beat_ms) {
                char cmd[256];
                snprintf(cmd, sizeof(cmd), "BEAT %s cycle ok\n", specs[i].name);
                if (send_cmd(fd, is_socket, cmd) != 0) {
                    close(fd);
                    return EXIT_FAILURE;
                }
                specs[i].next_beat_ms = now + specs[i].period_ms;
            }
        }
        struct timespec slp = {0, 50000000L}; /* 50 ms cadence */
        nanosleep(&slp, NULL);
    }

    close(fd);
    return EXIT_SUCCESS;
}
