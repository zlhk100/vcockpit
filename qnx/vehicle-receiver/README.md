<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# vehicle-receiver

A QNX 8.0 program that takes vehicle signals from the host and puts them
where [`cluster-gauge`](../cluster-gauge/) can read them. It also reports
faults found by [`telltale-monitor`](../telltale-monitor/) to the host. It is
developed following ASIL-B-oriented practices; it is not certified.

## Signals

It receives UDP datagrams on port 29900 from the
[forwarder](../../vecu/forwarder/README.md). It checks every field first:
length, magic number, version, signal count, reserved bytes, flag bits, speed
(a finite number, 0 to 250 km/h) and a sequence number that differs from the
last one. A datagram that fails is dropped and counted by reason.

The result is one 64-bit word in the shared object `/vcockpit-vehicle-state`
([layout](../common/vehicle_state.h)), written after every accepted datagram
and every 50 ms. The object is created with the first accepted datagram and
removed at exit.

A signal is not valid if it is more than 300 ms old when its datagram
arrives. All signals are not valid if no datagram was accepted for 300 ms.

## Fault notices

It reads `/vcockpit-monitor-faults` ([layout](../common/monitor_faults.h)),
which it never writes. When the fault mask changes, and every second while it
is not 0, it sends one datagram to 10.0.2.2:29901. That is how QEMU user
networking names the host. A failed send is counted and never blocks.

## Run

Build and check as for the gauge, with the SDP environment sourced: `make`
and `make check`. In the guest, start it before the gauge:

```bash
./vehicle-receiver &
./cluster-gauge --source vehicle &
```

Start the monitor once the gauge is on screen. The order on the host is in
the [forwarder README](../../vecu/forwarder/README.md#start-everything-by-hand).

| Option | Effect |
|---|---|
| `--priority N` | Run at `SCHED_RR` priority N |
| `--help`, `--version` | Print and exit |

```
vehicle-receiver: valid mask=0x1f t=4083
vehicle-receiver: stale mask=0x1f t=207407
```

Bits of the mask: 0 speed, 1 turn left, 2 turn right, 3 parking brake, 4 low
brake fluid. `t` is the time since start in ms. Every 10 s a status line
gives accepted datagrams, drops by reason, stale signals, notices and the
longest cycle. A start-up failure names the call that failed and exits with
status 1. SIGINT or SIGTERM stops it with status 0.

One thread runs all of it, with no heap, no signal handler and no writable
static storage. Each cycle waits at most 50 ms and reads at most 32
datagrams.

## Limits

- The datagrams are not signed. A program on the host can send well-formed
  false signals or fault notices. This is accepted because the host opens
  these ports only on 127.0.0.1. It is not safe on a shared machine or in a
  real vehicle.
- A flood of datagrams costs processor time in the guest. 200 per second left
  the longest cycle at 52 ms in the tested guest.
- The 300 ms limit is a design target, not derived from a hazard analysis.
