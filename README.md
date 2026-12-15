# QNX-Pulse

QNX-Pulse helps a QNX 8.0 developer investigate a missed heartbeat. The host inspector shows which worker stopped reporting, which deadlines it missed and what to check on the target. Paste a `pidin` sample to see the threads in the same process. A thread in `REPLY` can point you to the server PID to inspect next.

By [Saiyam Jain](https://github.com/saiyam-jain-dev) for the QNX Global Hackathon, Developer Tooling & Host Tools.

## Try an incident in one minute

Run the inspector with Python 3.10 or newer. It uses the standard library.

```sh
python host/server.py --mode demo
```

Open [the inspector](http://127.0.0.1:8765). Click **Deadlock** on `lidar_ingest`. After its 1,200 ms deadline, look for one miss while the other workers keep reporting. Click **Load example** and **Analyze threads**. The sample shows a thread waiting for a reply from PID 6200. Server thread 2 is READY. That means it can run, but the sample cannot tell you which thread will reply. **Save analysis** downloads that report with the watchdog snapshot taken at analysis time.

Click **Recover**. The counter moves when the next heartbeat arrives. **Export JSON** downloads the current snapshot separately. Both files stay on your machine.

The built-in demo simulates workers and PIDs. Each fault suppresses heartbeats and tags the test scenario. It does not lock an application or change its scheduling policy. One thread sample cannot diagnose a deadlock.

## Use a QNX 8.0 capture

Run `pidin -F '%a %b %J %B'` on the same QNX target during an incident. Paste the output under **QNX 8.0 thread analysis** or save it as `threads.txt` and combine it with a previously exported bundle on the host.

```sh
python host/pidin.py qnx-pulse-bundle.json threads.txt
```

The [analyzer](host/pidin.py) joins the process and thread IDs to the registered workers. For `SEND` and `REPLY`, the report lists threads for the server PID when they appear in the same capture. The JSON field `server_threads` groups those threads by PID, even if the server has no watchdog registration. Several workers can share one process. The report lists them together to avoid assigning blame to a particular thread. Compare repeated captures from the same run because a PID can be reused.

## Run the C service on Linux or WSL

In one shell, run `bash target/tests/run_live_demo.sh` with GCC and GNU Make installed. In another, run `python3 host/server.py --mode live`. The dashboard labels this build `posix-host-sim`. It exercises the same C registry and TCP bridge as the QNX target. The four example workers share one process and report its actual PID. Their priority fields are test inputs.

To keep other demos running, use `PG_PORT=19700 bash target/tests/run_live_demo.sh` with `python3 host/server.py --mode live --target-port 19700 --listen-port 18765`.

The bridge listens on all interfaces and accepts control commands without authentication. Use an isolated test network or QEMU user networking with host forwarding bound to loopback. The HTTP inspector defaults to loopback. No external service or API key is required.

## Native target build

The native source targets QNX SDP 8.0, `qcc` and GNU Make on Linux, with QEMU x86_64 as the reference target. The host workflows above were exercised locally. Native compilation and QEMU execution still need verification with an installed SDP.

```sh
source ~/qnx800/qnxsdp-env.sh
make -C target target-qnx ARCH=x86_64
```

Copy `pulseguard_resmgr` and `worker_sim` from `target/build/qnx-x86_64/` into QEMU. Forward TCP 17700 to the guest. On QNX run the following commands, waiting for the device to appear before starting the worker.

```sh
./pulseguard_resmgr --port 17700 --tick-ms 250 &
ls -l /dev/pulseguard
./worker_sim &
cat /dev/pulseguard
```

On the host, run `python3 host/server.py --mode live --target-host 127.0.0.1 --target-port 17700`. See the [codelab](docs/CODELAB.md) for deployment steps and the expected results. The [resource manager](target/src/pulseguard_resmgr.c) attaches `/dev/pulseguard` and schedules watchdog sweeps with a monotonic timer pulse. The [worker](target/src/worker_sim.c) writes to this device first and falls back to TCP if the open fails.

## Tests and design

Run `bash target/tests/run_e2e.sh` on Linux or WSL for the C tests, all three TCP fault scenarios and the Python suite. Set `PG_TEST_PORT` to choose a free test port. Run `python host/tests/test_host.py -v` for just the host tests. [Design notes](docs/SDLC_DESIGN.md) explain the timing and counter rules.

[MIT license](LICENSE)
