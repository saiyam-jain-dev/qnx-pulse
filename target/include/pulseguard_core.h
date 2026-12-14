#ifndef PULSEGUARD_CORE_H
#define PULSEGUARD_CORE_H

#include "pulseguard_protocol.h"
#include <pthread.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    pthread_mutex_t lock;
    pg_worker_t workers[PG_MAX_WORKERS];
    pg_event_t events[PG_MAX_EVENTS];
    uint32_t worker_count;
    uint32_t event_head;
    uint32_t event_total;
    uint64_t start_ms;
    uint64_t last_tick_ms;
    uint64_t sweep_count;
    uint64_t total_beats;
    uint64_t total_missed_deadlines;
    uint64_t total_recoveries;
    uint64_t next_event_seq;
} pg_registry_t;

void pg_registry_init(pg_registry_t *reg, uint64_t now_ms);
void pg_registry_destroy(pg_registry_t *reg);

/* Worker lifecycle and heartbeat API */
int pg_registry_register(pg_registry_t *reg, const char *name, int32_t pid,
                         uint32_t priority, uint64_t timeout_ms, uint64_t now_ms);
int pg_registry_heartbeat(pg_registry_t *reg, const char *name, uint64_t now_ms, const char *note);

/* Watchdog sweep & fault injection */
int pg_registry_sweep(pg_registry_t *reg, uint64_t now_ms);
int pg_registry_inject_fault(pg_registry_t *reg, const char *name, pg_fault_mode_t fault, uint64_t now_ms);
int pg_registry_recover_worker(pg_registry_t *reg, const char *name, uint64_t now_ms);
void pg_registry_reset_counters(pg_registry_t *reg, uint64_t now_ms);

/* Thread-safe snapshots and JSON serialization */
pg_summary_t pg_registry_get_summary(pg_registry_t *reg, uint64_t now_ms);
int pg_registry_get_worker(pg_registry_t *reg, const char *name, pg_worker_t *out_worker);
int pg_registry_format_json(pg_registry_t *reg, uint64_t now_ms, char *buf, size_t buf_size);
int pg_registry_format_text(pg_registry_t *reg, uint64_t now_ms, char *buf, size_t buf_size);

/* Monotonic clock helper in milliseconds */
uint64_t pg_monotonic_ms(void);

#ifdef __cplusplus
}
#endif

#endif /* PULSEGUARD_CORE_H */
