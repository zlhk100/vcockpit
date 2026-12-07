<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# vcockpit-state

A QNX 8.0 program that prints what the cockpit programs share in memory:
the telltales [`cluster-gauge`](../cluster-gauge/) commands, the vehicle
signals it reads, and the faults
[`telltale-monitor`](../telltale-monitor/) has latched. It only reads.

```bash
./vcockpit-state
```

prints one line and exits:

```
t_mono_ns=1122824920802 t_real_ns=1796331293926721003 commanded=0x000004dd50fb0000 vehicle=absent faults=0x0000001500000020 late=0
```

| Field | Meaning |
|---|---|
| `t_mono_ns`, `t_real_ns` | time of the sample, monotonic and real-time clock |
| `commanded` | the word in `/vcockpit-telltale-state` ([layout](../common/telltale_layout.h)) |
| `vehicle` | the word in `/vcockpit-vehicle-state` ([layout](../common/vehicle_state.h)) |
| `faults` | the word in `/vcockpit-monitor-faults` ([layout](../common/monitor_faults.h)) |
| `late` | 1 if the sample ran more than half a period after it was due |

A word is `absent` while its shared object does not exist.

## The three words

Each word is 64 bits, printed in hexadecimal. In each, bits 63..32 are a
sequence number that grows by one per publish and is 0 only before the
first publish.

`commanded`, written by the gauge once per frame:

| Bits | Meaning |
|---|---|
| 31..16 | the gauge's time since it started, ms, modulo 65536 |
| 15 | vehicle signals lost: the gauge shows its fail-safe |
| 5..0 | telltales commanded on: 0 turn left, 1 turn right, 2 seat belt, 3 high beam, 4 check engine, 5 brake |

`vehicle`, written by `vehicle-receiver` on each update:

| Bits | Meaning |
|---|---|
| 31..16 | speed in 0.01 km/h, 0 to 25000; `0xffff` when not valid |
| 9..5 | valid: 5 speed, 6 turn left, 7 turn right, 8 parking brake, 9 brake fluid low |
| 3..0 | values: 0 turn left, 1 turn right, 2 parking brake engaged, 3 brake fluid low |

`faults`, written by the monitor when it latches a fault and once a second:

| Bits | Meaning |
|---|---|
| 5..0 | a telltale displayed wrongly, numbered as in `commanded` |
| 13 | the commanded word was not valid |
| 14 | the gauge stopped updating |

All other bits are 0. In the example above, the gauge commands no
telltale (low bits `0x0000`), the receiver has not started, and the
monitor has latched one fault, the brake telltale (`0x0020`).

The guest's clocks are its own: its real-time clock (`t_real_ns`) is not
synchronised with the host's and can differ from it noticeably. To line up
guest samples with host logs, find one event seen on both sides, such as a
signal change sent from the host, and take the offset from it.

## Sampling

```bash
./vcockpit-state --every 10 --out /tmp/state.log &
```

| Option | Effect |
|---|---|
| `--every N` | Sample every N ms, 10 to 1000. Writes a line when any word changed since the last sample, and one line per second |
| `--out FILE` | Append to FILE instead of standard output |
| `--priority P` | Run at `SCHED_RR` priority P |
| `--help`, `--version` | Print and exit |

`--out` and `--priority` need `--every`. An invalid option prints the usage
and exits with status 2. SIGINT or SIGTERM stops it with status 0. At
64 MiB it writes one last line and exits with status 0. Its start-up line,
with the scheduling in effect, goes to standard error.

## From the host, over SSH

With key login set up ([the QNX guest](../../docs/qnx-guest.md#command-path-into-the-guest)),
start sampling in the background, stop it, and fetch the file:

```bash
ssh -p 2223 -i ~/.ssh/your-key root@127.0.0.1 \
    'vcockpit-state --every 10 --out /tmp/state.log > /tmp/state.err 2>&1 < /dev/null &'
ssh -p 2223 -i ~/.ssh/your-key root@127.0.0.1 slay -s SIGTERM vcockpit-state
ssh -p 2223 -i ~/.ssh/your-key root@127.0.0.1 cat /tmp/state.log > state.log
```

Redirect all three standard streams, as above, so that the SSH session can
end while `vcockpit-state` keeps running. `slay` exits with the number of
processes it signalled, so status 1 means it worked. The guest runs with
`-snapshot`, so the file is gone when the cockpit stops.

## Build and check

As for the gauge, with the SDP environment sourced: `make` builds
`build/vcockpit-state`; `make check` runs the QNX build, the host test of
the line and the `late` rule, the static-storage and forbidden-call checks,
a check that nothing is opened for writing, `cppcheck` and `clang-tidy`.

## Limits

- A change shorter than one sample period can be missed.
- If a program restarts and replaces its shared object, the old word is
  shown for up to one second.
- In the tested guest, 12001 lines at 10 ms had a median spacing of 10.0 ms
  and none was late. Other machines may differ.
