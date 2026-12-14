#ifndef TELEMETRY_BRIDGE_H
#define TELEMETRY_BRIDGE_H

#include "pulseguard_core.h"
#include <stdatomic.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    pg_registry_t *registry;
    uint16_t port;
    atomic_int running;
    struct pg_client_slot *clients;
    int listen_fd;
    pthread_t thread;
} pg_bridge_t;

int pg_bridge_start(pg_bridge_t *bridge, pg_registry_t *reg, uint16_t port);
void pg_bridge_stop(pg_bridge_t *bridge);

/* Exported for deterministic unit tests without needing socket roundtrips */
int pg_bridge_handle_line(pg_registry_t *reg, const char *line, uint64_t now_ms,
                          char *out_buf, size_t out_size);

#ifdef __cplusplus
}
#endif

#endif /* TELEMETRY_BRIDGE_H */
