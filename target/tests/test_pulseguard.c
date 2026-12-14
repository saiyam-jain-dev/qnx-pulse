#include "pulseguard_core.h"
#include "telemetry_bridge.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_register_and_heartbeat(void) {
    pg_registry_t reg;
    pg_registry_init(&reg, 1000);

    int idx = pg_registry_register(&reg, "nav_planner", 401, 24, 1500, 1000);
    assert(idx == 0);

    pg_worker_t w;
    assert(pg_registry_get_worker(&reg, "nav_planner", &w) == 0);
    assert(w.state == PG_STATE_INIT);
    assert(w.priority == 24);
    assert(w.timeout_ms == 1500);

    assert(pg_registry_heartbeat(&reg, "nav_planner", 1200, "loop ok") == 0);
    assert(pg_registry_get_worker(&reg, "nav_planner", &w) == 0);
    assert(w.state == PG_STATE_HEALTHY);
    assert(w.beat_count == 1);

    pg_registry_destroy(&reg);
}

static void test_warn_expire_and_recover(void) {
    pg_registry_t reg;
    pg_registry_init(&reg, 1000);

    assert(pg_registry_register(&reg, "lidar_ingest", 402, 22, 1000, 1000) == 0);
    assert(pg_registry_heartbeat(&reg, "lidar_ingest", 1000, NULL) == 0);

    /* At 700ms (70% of 1000ms), worker enters WARN without counting a miss */
    assert(pg_registry_sweep(&reg, 1700) == 0);
    pg_worker_t w;
    assert(pg_registry_get_worker(&reg, "lidar_ingest", &w) == 0);
    assert(w.state == PG_STATE_WARN);
    assert(w.missed_deadlines == 0);

    /* At 2050ms (>= 1000ms elapsed since last beat), worker expires once */
    assert(pg_registry_sweep(&reg, 2050) == 1);
    assert(pg_registry_get_worker(&reg, "lidar_ingest", &w) == 0);
    assert(w.state == PG_STATE_EXPIRED);
    assert(w.missed_deadlines == 1);

    /* Subsequent sweep while still expired should not double-count the same miss */
    assert(pg_registry_sweep(&reg, 2300) == 0);
    assert(pg_registry_get_worker(&reg, "lidar_ingest", &w) == 0);
    assert(w.missed_deadlines == 1);

    /* Fresh heartbeat restores HEALTHY and increments recovery count */
    assert(pg_registry_heartbeat(&reg, "lidar_ingest", 2400, "recovered") == 0);
    assert(pg_registry_get_worker(&reg, "lidar_ingest", &w) == 0);
    assert(w.state == PG_STATE_HEALTHY);
    assert(w.recovery_count == 1);

    pg_registry_destroy(&reg);
}

static void test_fault_injection_suppresses_heartbeat(void) {
    pg_registry_t reg;
    pg_registry_init(&reg, 5000);

    assert(pg_registry_register(&reg, "can_gateway", 403, 18, 1000, 5000) == 0);
    assert(pg_registry_heartbeat(&reg, "can_gateway", 5100, NULL) == 0);

    assert(pg_registry_inject_fault(&reg, "can_gateway", PG_FAULT_DEADLOCK, 5200) == 0);

    /* Stale heartbeats while stalled/deadlocked return 1 (suppressed) */
    assert(pg_registry_heartbeat(&reg, "can_gateway", 5400, "ignored") == 1);

    assert(pg_registry_sweep(&reg, 6200) == 1);
    pg_worker_t w;
    assert(pg_registry_get_worker(&reg, "can_gateway", &w) == 0);
    assert(w.state == PG_STATE_EXPIRED);
    assert(w.injected_fault == PG_FAULT_DEADLOCK);

    assert(pg_registry_recover_worker(&reg, "can_gateway", 6300) == 0);
    assert(pg_registry_get_worker(&reg, "can_gateway", &w) == 0);
    assert(w.state == PG_STATE_EXPIRED);
    assert(w.injected_fault == PG_FAULT_NONE);
    assert(w.recovery_count == 0);
    assert(pg_registry_sweep(&reg, 7000) == 0);
    assert(pg_registry_heartbeat(&reg, "can_gateway", 7100, "ok") == 0);
    assert(pg_registry_get_worker(&reg, "can_gateway", &w) == 0);
    assert(w.state == PG_STATE_HEALTHY);
    assert(w.recovery_count == 1);

    pg_registry_destroy(&reg);
}

static void test_starvation_and_counter_reset(void) {
    pg_registry_t reg;
    pg_registry_init(&reg, 1000);
    assert(pg_registry_register(&reg, "ctrl", 1, 20, 1000, 1000) == 0);
    assert(pg_registry_heartbeat(&reg, "ctrl", 1000, NULL) == 0);
    assert(pg_registry_inject_fault(&reg, "ctrl", PG_FAULT_CPU_STARVE, 1050) == 0);
    assert(pg_registry_heartbeat(&reg, "ctrl", 1800, NULL) == 1);
    assert(pg_registry_sweep(&reg, 2000) == 1);
    pg_registry_reset_counters(&reg, 2100);
    assert(pg_registry_heartbeat(&reg, "ctrl", 2200, NULL) == 1);
    assert(pg_registry_sweep(&reg, 2300) == 0);
    pg_summary_t s = pg_registry_get_summary(&reg, 2300);
    assert(s.expired_workers == 1 && s.total_missed_deadlines == 0);
    pg_registry_destroy(&reg);
}

static void test_bridge_commands_and_json_escaping(void) {
    pg_registry_t reg;
    pg_registry_init(&reg, 1000);
    char out[8192];

    assert(pg_bridge_handle_line(&reg, "PING", 1000, out, sizeof(out)) == 0);
    assert(strstr(out, "\"pong\":true") != NULL);
    assert(pg_bridge_handle_line(&reg, "REGISTER bad\"name", 1000, out, sizeof(out)) == -1);
    assert(pg_bridge_handle_line(&reg, "REGISTER extra 1 2 -1", 1000, out, sizeof(out)) == -1);
    assert(pg_bridge_handle_line(&reg, "REGISTER a 2 3 4294967296", 1000, out, sizeof(out)) == -1);
    assert(pg_bridge_handle_line(&reg, "REGISTER a\nRESET", 1000, out, sizeof(out)) == -1);

    assert(pg_bridge_handle_line(&reg, "REGISTER tele_tx 500 12 2000", 1100, out, sizeof(out)) == 0);
    assert(pg_bridge_handle_line(&reg, "BEAT tele_tx quote \"check\" \\ path", 1200, out, sizeof(out)) == 0);
    assert(pg_bridge_handle_line(&reg, "STATUS", 1300, out, sizeof(out)) == 0);
    assert(strstr(out, "\"device\":\"/dev/pulseguard\"") != NULL);
    assert(strstr(out, "tele_tx") != NULL);
    assert(strstr(out, "\\\"check\\\"") != NULL);

    assert(pg_bridge_handle_line(&reg, "FAULT tele_tx INVALID_MODE", 1400, out, sizeof(out)) == -1);
    assert(pg_bridge_handle_line(&reg, "FAULT tele_tx STALL", 1400, out, sizeof(out)) == 0);
    assert(pg_bridge_handle_line(&reg, "RECOVER tele_tx", 1500, out, sizeof(out)) == 0);
    assert(pg_bridge_handle_line(&reg, "RESET", 1600, out, sizeof(out)) == 0);

    pg_summary_t s = pg_registry_get_summary(&reg, 1600);
    assert(s.active_workers == 1);
    assert(s.total_beats == 0);
    assert(s.total_recoveries == 0);

    pg_registry_destroy(&reg);
}

int main(void) {
    test_register_and_heartbeat();
    test_warn_expire_and_recover();
    test_fault_injection_suppresses_heartbeat();
    test_bridge_commands_and_json_escaping();
    test_starvation_and_counter_reset();
    printf("All QNX-Pulse C unit tests passed (5/5 suites).\n");
    return 0;
}
