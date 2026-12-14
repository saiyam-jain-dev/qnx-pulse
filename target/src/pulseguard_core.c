#define _POSIX_C_SOURCE 200809L

#include "pulseguard_core.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

const char *pg_state_to_str(pg_worker_state_t state) {
    switch (state) {
        case PG_STATE_INIT:       return "INIT";
        case PG_STATE_HEALTHY:    return "HEALTHY";
        case PG_STATE_WARN:       return "WARN";
        case PG_STATE_EXPIRED:    return "EXPIRED";
        case PG_STATE_RECOVERING: return "RECOVERING";
        default:                  return "UNKNOWN";
    }
}

const char *pg_fault_to_str(pg_fault_mode_t fault) {
    switch (fault) {
        case PG_FAULT_NONE:       return "NONE";
        case PG_FAULT_STALL:      return "STALL";
        case PG_FAULT_DEADLOCK:   return "DEADLOCK";
        case PG_FAULT_CPU_STARVE: return "CPU_STARVE";
        default:                  return "UNKNOWN";
    }
}

pg_fault_mode_t pg_fault_from_str(const char *str) {
    if (str == NULL) {
        return PG_FAULT_NONE;
    }
    if (strcmp(str, "STALL") == 0 || strcmp(str, "stall") == 0) {
        return PG_FAULT_STALL;
    }
    if (strcmp(str, "DEADLOCK") == 0 || strcmp(str, "deadlock") == 0) {
        return PG_FAULT_DEADLOCK;
    }
    if (strcmp(str, "CPU_STARVE") == 0 || strcmp(str, "cpu_starve") == 0) {
        return PG_FAULT_CPU_STARVE;
    }
    return PG_FAULT_NONE;
}

uint64_t pg_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static void copy_safe(char *dst, size_t dst_size, const char *src) {
    if (dst == NULL || dst_size == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t len = strnlen(src, dst_size - 1);
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void append_json_escaped(char *buf, size_t buf_size, size_t *offset, const char *src) {
    if (*offset >= buf_size) {
        return;
    }
    const char *p = (src != NULL) ? src : "";
    while (*p != '\0' && (*offset + 2) < buf_size) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            if (*offset + 3 >= buf_size) break;
            buf[(*offset)++] = '\\';
            buf[(*offset)++] = (char)c;
        } else if (c == '\n') {
            if (*offset + 3 >= buf_size) break;
            buf[(*offset)++] = '\\';
            buf[(*offset)++] = 'n';
        } else if (c == '\r') {
            if (*offset + 3 >= buf_size) break;
            buf[(*offset)++] = '\\';
            buf[(*offset)++] = 'r';
        } else if (c == '\t') {
            if (*offset + 3 >= buf_size) break;
            buf[(*offset)++] = '\\';
            buf[(*offset)++] = 't';
        } else if (c < 0x20) {
            buf[(*offset)++] = ' ';
        } else {
            buf[(*offset)++] = (char)c;
        }
        p++;
    }
    buf[*offset] = '\0';
}

static void append_event_locked(pg_registry_t *reg, uint64_t now_ms, const char *worker_name,
                                pg_worker_state_t from_state, pg_worker_state_t to_state,
                                const char *detail) {
    pg_event_t *ev = &reg->events[reg->event_head];
    ev->seq = ++reg->next_event_seq;
    ev->timestamp_ms = now_ms - reg->start_ms;
    copy_safe(ev->worker_name, sizeof(ev->worker_name), worker_name);
    ev->from_state = from_state;
    ev->to_state = to_state;
    copy_safe(ev->detail, sizeof(ev->detail), detail);

    reg->event_head = (reg->event_head + 1) % PG_MAX_EVENTS;
    if (reg->event_total < PG_MAX_EVENTS) {
        reg->event_total++;
    }
}

static int find_worker_locked(const pg_registry_t *reg, const char *name) {
    if (name == NULL || name[0] == '\0') {
        return -1;
    }
    for (uint32_t i = 0; i < reg->worker_count; i++) {
        if (strncmp(reg->workers[i].name, name, PG_NAME_LEN) == 0) {
            return (int)i;
        }
    }
    return -1;
}

void pg_registry_init(pg_registry_t *reg, uint64_t now_ms) {
    if (reg == NULL) {
        return;
    }
    memset(reg, 0, sizeof(*reg));
    pthread_mutex_init(&reg->lock, NULL);
    reg->start_ms = now_ms;
    reg->last_tick_ms = now_ms;
}

void pg_registry_destroy(pg_registry_t *reg) {
    if (reg == NULL) {
        return;
    }
    pthread_mutex_destroy(&reg->lock);
}

int pg_registry_register(pg_registry_t *reg, const char *name, int32_t pid,
                         uint32_t priority, uint64_t timeout_ms, uint64_t now_ms) {
    if (reg == NULL || name == NULL || name[0] == '\0' || timeout_ms == 0) {
        return -1;
    }

    pthread_mutex_lock(&reg->lock);
    int idx = find_worker_locked(reg, name);
    if (idx >= 0) {
        pg_worker_t *w = &reg->workers[idx];
        w->pid = pid;
        w->priority = priority;
        w->timeout_ms = timeout_ms;
        w->last_beat_ms = now_ms;
        w->injected_fault = PG_FAULT_NONE;
        pg_worker_state_t prev = w->state;
        w->state = PG_STATE_HEALTHY;
        copy_safe(w->last_note, sizeof(w->last_note), "re-registered");
        append_event_locked(reg, now_ms, w->name, prev, PG_STATE_HEALTHY, "worker re-registered");
        pthread_mutex_unlock(&reg->lock);
        return idx;
    }

    if (reg->worker_count >= PG_MAX_WORKERS) {
        pthread_mutex_unlock(&reg->lock);
        return -1;
    }

    idx = (int)reg->worker_count++;
    pg_worker_t *w = &reg->workers[idx];
    memset(w, 0, sizeof(*w));
    copy_safe(w->name, sizeof(w->name), name);
    w->pid = pid;
    w->priority = priority;
    w->timeout_ms = timeout_ms;
    w->registered_ms = now_ms;
    w->last_beat_ms = now_ms;
    w->state = PG_STATE_INIT;
    w->injected_fault = PG_FAULT_NONE;
    copy_safe(w->last_note, sizeof(w->last_note), "registered");
    append_event_locked(reg, now_ms, w->name, PG_STATE_INIT, PG_STATE_INIT, "worker registered");

    pthread_mutex_unlock(&reg->lock);
    return idx;
}

int pg_registry_heartbeat(pg_registry_t *reg, const char *name, uint64_t now_ms, const char *note) {
    if (reg == NULL || name == NULL) {
        return -1;
    }

    pthread_mutex_lock(&reg->lock);
    int idx = find_worker_locked(reg, name);
    if (idx < 0) {
        pthread_mutex_unlock(&reg->lock);
        return -1;
    }

    pg_worker_t *w = &reg->workers[idx];
    if (w->injected_fault == PG_FAULT_STALL || w->injected_fault == PG_FAULT_DEADLOCK) {
        /* While fault-injected, incoming stale heartbeats are suppressed so watchdog expiry can be observed deterministically. */
        pthread_mutex_unlock(&reg->lock);
        return 1;
    }

    pg_worker_state_t prev = w->state;
    w->last_beat_ms = now_ms;
    w->beat_count++;
    reg->total_beats++;
    w->state = PG_STATE_HEALTHY;
    if (note != NULL && note[0] != '\0') {
        copy_safe(w->last_note, sizeof(w->last_note), note);
    } else {
        copy_safe(w->last_note, sizeof(w->last_note), "heartbeat ok");
    }

    if (prev == PG_STATE_EXPIRED || prev == PG_STATE_RECOVERING || prev == PG_STATE_WARN || prev == PG_STATE_INIT) {
        if (prev == PG_STATE_EXPIRED || prev == PG_STATE_RECOVERING) {
            w->recovery_count++;
            reg->total_recoveries++;
            append_event_locked(reg, now_ms, w->name, prev, PG_STATE_HEALTHY, "heartbeat restored");
        } else if (prev == PG_STATE_INIT) {
            append_event_locked(reg, now_ms, w->name, prev, PG_STATE_HEALTHY, "initial heartbeat");
        } else {
            append_event_locked(reg, now_ms, w->name, prev, PG_STATE_HEALTHY, "warn cleared");
        }
    }

    pthread_mutex_unlock(&reg->lock);
    return 0;
}

int pg_registry_sweep(pg_registry_t *reg, uint64_t now_ms) {
    if (reg == NULL) {
        return 0;
    }

    int expired_transitions = 0;
    pthread_mutex_lock(&reg->lock);
    reg->last_tick_ms = now_ms;
    reg->sweep_count++;

    for (uint32_t i = 0; i < reg->worker_count; i++) {
        pg_worker_t *w = &reg->workers[i];
        if (now_ms < w->last_beat_ms) {
            continue;
        }
        uint64_t elapsed = now_ms - w->last_beat_ms;
        uint64_t warn_threshold = (w->timeout_ms * 70ULL) / 100ULL;
        if (warn_threshold == 0) {
            warn_threshold = 1;
        }

        if (w->state == PG_STATE_RECOVERING) {
            continue;
        }

        if (elapsed >= w->timeout_ms) {
            if (w->state != PG_STATE_EXPIRED) {
                pg_worker_state_t prev = w->state;
                w->state = PG_STATE_EXPIRED;
                w->missed_deadlines++;
                reg->total_missed_deadlines++;
                expired_transitions++;
                if (w->injected_fault != PG_FAULT_NONE) {
                    copy_safe(w->last_note, sizeof(w->last_note), "watchdog expired during injected fault");
                    append_event_locked(reg, now_ms, w->name, prev, PG_STATE_EXPIRED,
                                        "deadline expired (fault injected)");
                } else {
                    copy_safe(w->last_note, sizeof(w->last_note), "watchdog deadline missed");
                    append_event_locked(reg, now_ms, w->name, prev, PG_STATE_EXPIRED,
                                        "heartbeat deadline missed");
                }
            }
        } else if (elapsed >= warn_threshold) {
            if (w->state == PG_STATE_HEALTHY || w->state == PG_STATE_INIT) {
                pg_worker_state_t prev = w->state;
                w->state = PG_STATE_WARN;
                copy_safe(w->last_note, sizeof(w->last_note), "approaching deadline");
                append_event_locked(reg, now_ms, w->name, prev, PG_STATE_WARN, "approaching timeout window");
            }
        }
    }

    pthread_mutex_unlock(&reg->lock);
    return expired_transitions;
}

int pg_registry_inject_fault(pg_registry_t *reg, const char *name, pg_fault_mode_t fault, uint64_t now_ms) {
    if (reg == NULL || name == NULL) {
        return -1;
    }

    pthread_mutex_lock(&reg->lock);
    int idx = find_worker_locked(reg, name);
    if (idx < 0) {
        pthread_mutex_unlock(&reg->lock);
        return -1;
    }

    pg_worker_t *w = &reg->workers[idx];
    w->injected_fault = fault;
    if (fault == PG_FAULT_NONE) {
        copy_safe(w->last_note, sizeof(w->last_note), "fault cleared");
        append_event_locked(reg, now_ms, w->name, w->state, w->state, "fault cleared");
    } else {
        char msg[PG_REASON_LEN];
        snprintf(msg, sizeof(msg), "fault injected: %s", pg_fault_to_str(fault));
        copy_safe(w->last_note, sizeof(w->last_note), msg);
        append_event_locked(reg, now_ms, w->name, w->state, w->state, msg);
    }

    pthread_mutex_unlock(&reg->lock);
    return 0;
}

int pg_registry_recover_worker(pg_registry_t *reg, const char *name, uint64_t now_ms) {
    if (reg == NULL || name == NULL) {
        return -1;
    }

    pthread_mutex_lock(&reg->lock);
    int idx = find_worker_locked(reg, name);
    if (idx < 0) {
        pthread_mutex_unlock(&reg->lock);
        return -1;
    }

    pg_worker_t *w = &reg->workers[idx];
    pg_worker_state_t prev = w->state;
    w->injected_fault = PG_FAULT_NONE;
    w->state = PG_STATE_HEALTHY;
    w->last_beat_ms = now_ms;
    if (prev == PG_STATE_EXPIRED || prev == PG_STATE_RECOVERING) {
        w->recovery_count++;
        reg->total_recoveries++;
    }
    copy_safe(w->last_note, sizeof(w->last_note), "operator recovery completed");
    append_event_locked(reg, now_ms, w->name, prev, PG_STATE_HEALTHY, "manual recovery pulse accepted");

    pthread_mutex_unlock(&reg->lock);
    return 0;
}

void pg_registry_reset_counters(pg_registry_t *reg, uint64_t now_ms) {
    if (reg == NULL) {
        return;
    }
    pthread_mutex_lock(&reg->lock);
    reg->total_beats = 0;
    reg->total_missed_deadlines = 0;
    reg->total_recoveries = 0;
    for (uint32_t i = 0; i < reg->worker_count; i++) {
        reg->workers[i].beat_count = 0;
        reg->workers[i].missed_deadlines = 0;
        reg->workers[i].recovery_count = 0;
        reg->workers[i].last_beat_ms = now_ms;
        reg->workers[i].injected_fault = PG_FAULT_NONE;
        reg->workers[i].state = PG_STATE_HEALTHY;
        copy_safe(reg->workers[i].last_note, sizeof(reg->workers[i].last_note), "counters reset");
    }
    append_event_locked(reg, now_ms, "system", PG_STATE_HEALTHY, PG_STATE_HEALTHY, "counters reset by operator");
    pthread_mutex_unlock(&reg->lock);
}

pg_summary_t pg_registry_get_summary(pg_registry_t *reg, uint64_t now_ms) {
    pg_summary_t s;
    memset(&s, 0, sizeof(s));
    if (reg == NULL) {
        return s;
    }

    pthread_mutex_lock(&reg->lock);
    s.uptime_ms = (now_ms >= reg->start_ms) ? (now_ms - reg->start_ms) : 0;
    s.sweep_count = reg->sweep_count;
    s.active_workers = reg->worker_count;
    s.total_beats = reg->total_beats;
    s.total_missed_deadlines = reg->total_missed_deadlines;
    s.total_recoveries = reg->total_recoveries;
    for (uint32_t i = 0; i < reg->worker_count; i++) {
        if (reg->workers[i].state == PG_STATE_EXPIRED) {
            s.expired_workers++;
        }
    }
    pthread_mutex_unlock(&reg->lock);
    return s;
}

int pg_registry_get_worker(pg_registry_t *reg, const char *name, pg_worker_t *out_worker) {
    if (reg == NULL || name == NULL || out_worker == NULL) {
        return -1;
    }
    pthread_mutex_lock(&reg->lock);
    int idx = find_worker_locked(reg, name);
    if (idx < 0) {
        pthread_mutex_unlock(&reg->lock);
        return -1;
    }
    *out_worker = reg->workers[idx];
    pthread_mutex_unlock(&reg->lock);
    return 0;
}

int pg_registry_format_text(pg_registry_t *reg, uint64_t now_ms, char *buf, size_t buf_size) {
    if (reg == NULL || buf == NULL || buf_size == 0) {
        return -1;
    }

    pthread_mutex_lock(&reg->lock);
    uint64_t uptime = (now_ms >= reg->start_ms) ? (now_ms - reg->start_ms) : 0;
    size_t off = 0;
    int n = snprintf(buf + off, buf_size - off,
                     "QNX-Pulse Watchdog (/dev/pulseguard) | uptime=%" PRIu64 "ms sweeps=%" PRIu64
                     " workers=%u beats=%" PRIu64 " missed=%" PRIu64 " recoveries=%" PRIu64 "\n",
                     uptime, reg->sweep_count, reg->worker_count,
                     reg->total_beats, reg->total_missed_deadlines, reg->total_recoveries);
    if (n > 0) {
        off += ((size_t)n < buf_size - off) ? (size_t)n : (buf_size - off - 1);
    }

    for (uint32_t i = 0; i < reg->worker_count && off + 1 < buf_size; i++) {
        const pg_worker_t *w = &reg->workers[i];
        uint64_t age = (now_ms >= w->last_beat_ms) ? (now_ms - w->last_beat_ms) : 0;
        n = snprintf(buf + off, buf_size - off,
                     "  %-16s pid=%-6d prio=%-3u state=%-10s fault=%-10s age=%" PRIu64 "/%" PRIu64 "ms beats=%" PRIu64 " missed=%" PRIu64 "\n",
                     w->name, w->pid, w->priority, pg_state_to_str(w->state),
                     pg_fault_to_str(w->injected_fault), age, w->timeout_ms,
                     w->beat_count, w->missed_deadlines);
        if (n > 0) {
            off += ((size_t)n < buf_size - off) ? (size_t)n : (buf_size - off - 1);
        }
    }
    pthread_mutex_unlock(&reg->lock);
    return (int)off;
}

int pg_registry_format_json(pg_registry_t *reg, uint64_t now_ms, char *buf, size_t buf_size) {
    if (reg == NULL || buf == NULL || buf_size < 128) {
        return -1;
    }

    pthread_mutex_lock(&reg->lock);
    uint64_t uptime = (now_ms >= reg->start_ms) ? (now_ms - reg->start_ms) : 0;
    uint32_t expired_count = 0;
    for (uint32_t i = 0; i < reg->worker_count; i++) {
        if (reg->workers[i].state == PG_STATE_EXPIRED) {
            expired_count++;
        }
    }

    size_t off = 0;
    int n = snprintf(buf + off, buf_size - off,
                     "{\"type\":\"snapshot\",\"platform\":"
#ifdef __QNXNTO__
                     "\"qnx-neutrino-8.0\""
#else
                     "\"posix-host-sim\""
#endif
                     ",\"device\":\"/dev/pulseguard\",\"summary\":{"
                     "\"uptime_ms\":%" PRIu64 ",\"sweep_count\":%" PRIu64 ","
                     "\"active_workers\":%u,\"expired_workers\":%u,"
                     "\"total_beats\":%" PRIu64 ",\"total_missed_deadlines\":%" PRIu64 ","
                     "\"total_recoveries\":%" PRIu64 "},\"workers\":[",
                     uptime, reg->sweep_count, reg->worker_count, expired_count,
                     reg->total_beats, reg->total_missed_deadlines, reg->total_recoveries);
    if (n <= 0 || (size_t)n >= buf_size - off) {
        pthread_mutex_unlock(&reg->lock);
        return -1;
    }
    off += (size_t)n;

    for (uint32_t i = 0; i < reg->worker_count; i++) {
        const pg_worker_t *w = &reg->workers[i];
        uint64_t age = (now_ms >= w->last_beat_ms) ? (now_ms - w->last_beat_ms) : 0;
        n = snprintf(buf + off, buf_size - off, "%s{\"name\":\"", (i > 0) ? "," : "");
        if (n <= 0 || (size_t)n >= buf_size - off) break;
        off += (size_t)n;
        append_json_escaped(buf, buf_size, &off, w->name);

        n = snprintf(buf + off, buf_size - off,
                     "\",\"pid\":%d,\"priority\":%u,\"state\":\"%s\",\"fault\":\"%s\","
                     "\"timeout_ms\":%" PRIu64 ",\"age_ms\":%" PRIu64 ","
                     "\"beat_count\":%" PRIu64 ",\"missed_deadlines\":%" PRIu64 ","
                     "\"recovery_count\":%" PRIu64 ",\"note\":\"",
                     w->pid, w->priority, pg_state_to_str(w->state), pg_fault_to_str(w->injected_fault),
                     w->timeout_ms, age, w->beat_count, w->missed_deadlines, w->recovery_count);
        if (n <= 0 || (size_t)n >= buf_size - off) break;
        off += (size_t)n;
        append_json_escaped(buf, buf_size, &off, w->last_note);

        n = snprintf(buf + off, buf_size - off, "\"}");
        if (n <= 0 || (size_t)n >= buf_size - off) break;
        off += (size_t)n;
    }

    n = snprintf(buf + off, buf_size - off, "],\"events\":[");
    if (n > 0 && (size_t)n < buf_size - off) {
        off += (size_t)n;
    }

    uint32_t count = reg->event_total;
    uint32_t start = (reg->event_head + PG_MAX_EVENTS - count) % PG_MAX_EVENTS;
    uint32_t max_emit = (count > 16) ? 16 : count;
    uint32_t skip = count - max_emit;

    for (uint32_t i = 0; i < max_emit; i++) {
        uint32_t idx = (start + skip + i) % PG_MAX_EVENTS;
        const pg_event_t *ev = &reg->events[idx];
        n = snprintf(buf + off, buf_size - off, "%s{\"seq\":%" PRIu64 ",\"ts_ms\":%" PRIu64 ",\"worker\":\"",
                     (i > 0) ? "," : "", ev->seq, ev->timestamp_ms);
        if (n <= 0 || (size_t)n >= buf_size - off) break;
        off += (size_t)n;
        append_json_escaped(buf, buf_size, &off, ev->worker_name);

        n = snprintf(buf + off, buf_size - off, "\",\"from\":\"%s\",\"to\":\"%s\",\"detail\":\"",
                     pg_state_to_str(ev->from_state), pg_state_to_str(ev->to_state));
        if (n <= 0 || (size_t)n >= buf_size - off) break;
        off += (size_t)n;
        append_json_escaped(buf, buf_size, &off, ev->detail);

        n = snprintf(buf + off, buf_size - off, "\"}");
        if (n <= 0 || (size_t)n >= buf_size - off) break;
        off += (size_t)n;
    }

    n = snprintf(buf + off, buf_size - off, "]}");
    if (n > 0 && (size_t)n < buf_size - off) {
        off += (size_t)n;
    }

    pthread_mutex_unlock(&reg->lock);
    return (int)off;
}
