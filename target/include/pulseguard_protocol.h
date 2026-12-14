#ifndef PULSEGUARD_PROTOCOL_H
#define PULSEGUARD_PROTOCOL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PG_DEVICE_PATH          "/dev/pulseguard"
#define PG_DEFAULT_BRIDGE_PORT  17700
#define PG_MAX_WORKERS          16
#define PG_MAX_EVENTS           64
#define PG_NAME_LEN             32
#define PG_REASON_LEN           64

/* QNX pulse codes (usable within _PULSE_CODE_MINAVAIL.._PULSE_CODE_MAXAVAIL) */
#define PG_PULSE_CODE_TICK      10
#define PG_PULSE_CODE_RECOVERY  11

typedef enum {
    PG_STATE_INIT = 0,
    PG_STATE_HEALTHY = 1,
    PG_STATE_WARN = 2,
    PG_STATE_EXPIRED = 3,
    PG_STATE_RECOVERING = 4
} pg_worker_state_t;

typedef enum {
    PG_FAULT_NONE = 0,
    PG_FAULT_STALL = 1,
    PG_FAULT_DEADLOCK = 2,
    PG_FAULT_CPU_STARVE = 3
} pg_fault_mode_t;

typedef struct {
    char name[PG_NAME_LEN];
    int32_t pid;
    uint32_t priority;
    uint64_t timeout_ms;
    uint64_t last_beat_ms;
    uint64_t registered_ms;
    uint64_t beat_count;
    uint64_t missed_deadlines;
    uint64_t recovery_count;
    pg_worker_state_t state;
    pg_fault_mode_t injected_fault;
    char last_note[PG_REASON_LEN];
} pg_worker_t;

typedef struct {
    uint64_t seq;
    uint64_t timestamp_ms;
    char worker_name[PG_NAME_LEN];
    pg_worker_state_t from_state;
    pg_worker_state_t to_state;
    char detail[PG_REASON_LEN];
} pg_event_t;

typedef struct {
    uint64_t uptime_ms;
    uint64_t sweep_count;
    uint32_t active_workers;
    uint32_t expired_workers;
    uint64_t total_beats;
    uint64_t total_missed_deadlines;
    uint64_t total_recoveries;
} pg_summary_t;

#ifdef __QNXNTO__
#include <devctl.h>
#define PG_DCMD_BASE            0x400
#define DCMD_PULSEGUARD_STATUS  __DIOF(_DCMD_MISC, PG_DCMD_BASE + 1, pg_summary_t)
#define DCMD_PULSEGUARD_RESET   __DION(_DCMD_MISC, PG_DCMD_BASE + 2)
#endif

const char *pg_state_to_str(pg_worker_state_t state);
const char *pg_fault_to_str(pg_fault_mode_t fault);
pg_fault_mode_t pg_fault_from_str(const char *str);

#ifdef __cplusplus
}
#endif

#endif /* PULSEGUARD_PROTOCOL_H */
