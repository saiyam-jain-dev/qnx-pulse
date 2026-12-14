#define _POSIX_C_SOURCE 200809L

#include "pulseguard_core.h"
#include "telemetry_bridge.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __QNXNTO__
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/resmgr.h>
#include <sys/siginfo.h>
#endif

static volatile sig_atomic_t g_stop_requested = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop_requested = 1;
}

static void parse_cli_args(int argc, char **argv, uint16_t *out_port, uint32_t *out_tick_ms) {
    *out_port = PG_DEFAULT_BRIDGE_PORT;
    *out_tick_ms = 250;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p > 0 && p <= 65535) {
                *out_port = (uint16_t)p;
            }
        } else if (strcmp(argv[i], "--tick-ms") == 0 && i + 1 < argc) {
            int t = atoi(argv[++i]);
            if (t >= 50 && t <= 5000) {
                *out_tick_ms = (uint32_t)t;
            }
        }
    }
}

#ifdef __QNXNTO__

typedef struct {
    pg_registry_t *registry;
} pg_qnx_ctx_t;

static pg_qnx_ctx_t g_qnx_ctx;
static resmgr_connect_funcs_t g_connect_funcs;
static resmgr_io_funcs_t g_io_funcs;
static iofunc_attr_t g_attr;

static int pg_io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    char buf[8192];
    int len = pg_registry_format_text(g_qnx_ctx.registry, pg_monotonic_ms(), buf, sizeof(buf));
    if (len < 0) {
        return EIO;
    }

    off_t offset = ocb->offset;
    if (offset >= len) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return EOK;
    }

    size_t avail = (size_t)(len - offset);
    size_t nbytes = (msg->i.nbytes < avail) ? msg->i.nbytes : avail;
    SETIOV(ctp->iov, buf + offset, nbytes);
    MsgReplyv(ctp->rcvid, (int)nbytes, ctp->iov, 1);
    ocb->offset += (off_t)nbytes;
    return _RESMGR_NOREPLY;
}

static int pg_io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    char in_buf[512];
    size_t nbytes = msg->i.nbytes;
    if (nbytes >= sizeof(in_buf)) {
        nbytes = sizeof(in_buf) - 1;
    }
    if (resmgr_msgread(ctp, in_buf, nbytes, sizeof(msg->i)) < 0) {
        return errno;
    }
    in_buf[nbytes] = '\0';

    char out_buf[4096];
    pg_bridge_handle_line(g_qnx_ctx.registry, in_buf, pg_monotonic_ms(), out_buf, sizeof(out_buf));

    _IO_SET_WRITE_NBYTES(ctp, (int)msg->i.nbytes);
    return EOK;
}

static int pg_io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }

    void *data = _DEVCTL_DATA(msg->i);
    int nbytes = 0;

    switch (msg->i.dcmd) {
        case DCMD_PULSEGUARD_STATUS: {
            pg_summary_t *summary = (pg_summary_t *)data;
            *summary = pg_registry_get_summary(g_qnx_ctx.registry, pg_monotonic_ms());
            nbytes = (int)sizeof(*summary);
            break;
        }
        case DCMD_PULSEGUARD_RESET:
            pg_registry_reset_counters(g_qnx_ctx.registry, pg_monotonic_ms());
            break;
        default:
            return ENOSYS;
    }

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.nbytes = nbytes;
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + (size_t)nbytes);
}

static int pg_pulse_tick(message_context_t *ctp, int code, unsigned flags, void *handle) {
    (void)ctp;
    (void)code;
    (void)flags;
    pg_qnx_ctx_t *ctx = (pg_qnx_ctx_t *)handle;
    pg_registry_sweep(ctx->registry, pg_monotonic_ms());
    return 0;
}

int main(int argc, char **argv) {
    uint16_t port = PG_DEFAULT_BRIDGE_PORT;
    uint32_t tick_ms = 250;
    parse_cli_args(argc, argv, &port, &tick_ms);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    if (ThreadCtl(_NTO_TCTL_IO, 0) == -1) {
        perror("ThreadCtl(_NTO_TCTL_IO)");
    }

    pg_registry_t registry;
    pg_registry_init(&registry, pg_monotonic_ms());
    g_qnx_ctx.registry = &registry;

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("dispatch_create");
        return EXIT_FAILURE;
    }

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &g_connect_funcs, _RESMGR_IO_NFUNCS, &g_io_funcs);
    g_io_funcs.read = pg_io_read;
    g_io_funcs.write = pg_io_write;
    g_io_funcs.devctl = pg_io_devctl;
    iofunc_attr_init(&g_attr, S_IFNAM | 0666, 0, 0);

    resmgr_attr_t resmgr_attr;
    memset(&resmgr_attr, 0, sizeof(resmgr_attr));
    resmgr_attr.nparts_max = 1;
    resmgr_attr.msg_max_size = 2048;

    int res_id = resmgr_attach(dpp, &resmgr_attr, PG_DEVICE_PATH, _FTYPE_ANY, 0,
                               &g_connect_funcs, &g_io_funcs, &g_attr);
    if (res_id == -1) {
        perror("resmgr_attach(/dev/pulseguard)");
        return EXIT_FAILURE;
    }

    int pulse_code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, pg_pulse_tick, &g_qnx_ctx);
    int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, pulse_code, 0);

    timer_t timer_id;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer_id) == -1) {
        perror("timer_create");
        return EXIT_FAILURE;
    }

    struct itimerspec itime;
    itime.it_value.tv_sec = tick_ms / 1000;
    itime.it_value.tv_nsec = (long)(tick_ms % 1000) * 1000000L;
    itime.it_interval = itime.it_value;
    timer_settime(timer_id, 0, &itime, NULL);

    pg_bridge_t bridge;
    if (pg_bridge_start(&bridge, &registry, port) != 0) {
        fprintf(stderr, "Failed to start telemetry bridge on port %u\n", port);
        return EXIT_FAILURE;
    }

    printf("QNX-Pulse Resource Manager attached at %s (bridge tcp://0.0.0.0:%u, tick=%ums)\n",
           PG_DEVICE_PATH, port, tick_ms);
    fflush(stdout);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    while (!g_stop_requested) {
        ctp = dispatch_block(ctp);
        if (ctp != NULL) {
            dispatch_handler(ctp);
        }
    }

    pg_bridge_stop(&bridge);
    timer_delete(timer_id);
    pg_registry_destroy(&registry);
    return EXIT_SUCCESS;
}

#else

int main(int argc, char **argv) {
    uint16_t port = PG_DEFAULT_BRIDGE_PORT;
    uint32_t tick_ms = 250;
    parse_cli_args(argc, argv, &port, &tick_ms);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    pg_registry_t registry;
    pg_registry_init(&registry, pg_monotonic_ms());

    pg_bridge_t bridge;
    if (pg_bridge_start(&bridge, &registry, port) != 0) {
        fprintf(stderr, "Failed to start telemetry bridge on port %u\n", port);
        pg_registry_destroy(&registry);
        return EXIT_FAILURE;
    }

    printf("QNX-Pulse POSIX Simulation Daemon listening on tcp://0.0.0.0:%u (tick=%ums)\n",
           port, tick_ms);
    fflush(stdout);

    while (!g_stop_requested) {
        struct timespec ts;
        ts.tv_sec = tick_ms / 1000;
        ts.tv_nsec = (long)(tick_ms % 1000) * 1000000L;
        nanosleep(&ts, NULL);
        pg_registry_sweep(&registry, pg_monotonic_ms());
    }

    pg_bridge_stop(&bridge);
    pg_registry_destroy(&registry);
    return EXIT_SUCCESS;
}

#endif
