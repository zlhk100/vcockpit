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
