<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# Virtual chassis ECU

An ECU is a small computer in a car. This one is virtual: a
[Zephyr](https://zephyrproject.org/) program that runs in QEMU and sends
vehicle signals on a CAN bus. A CAN bus is the wire ECUs share. Here it is
`vcan0`, a bus that Linux provides in software.

The vECU (virtual ECU) plays a 60 second drive and repeats it. A host tool,
`vecu-step`, can set one signal at a time. The vECU also logs fault notices
that it receives from the cockpit.

It runs on its own. Nothing in the cockpit reads its signals yet.

| Path | Contents |
|---|---|
| `can/vcockpit-chassis.dbc` | Definition of the CAN frames |
| `chassis-vecu/` | The Zephyr program and its tests |
| `tools/vecu-step` | Host tool that sends step commands |

## Frames

| ID | Direction | Contents | Sent |
|---|---|---|---|
| 0x100 | from the vECU | speed | every 100 ms |
| 0x110 | from the vECU | left and right turn lamp | every 100 ms and on a change |
| 0x120 | from the vECU | parking brake, low brake fluid | every 100 ms and on a change |
| 0x300 | to the vECU | step command | once for each step |
| 0x140 | to the vECU | cockpit fault notice | by whatever reports the fault |

## Build and run

You need Zephyr v4.5.0 with its Python environment active, so that `west` is
found. You also need Zephyr SDK 1.0.1 and QEMU 9.2.4 with CAN support.
`ZEPHYR_BASE` and `ZEPHYR_SDK_INSTALL_DIR` must be set.

Create the CAN bus once after each boot of the host:

```sh
sudo modprobe vcan
sudo ip link add dev vcan0 type vcan
sudo ip link set vcan0 up
```

Build and start the vECU from this directory:

```sh
make -C chassis-vecu build
make -C chassis-vecu run QEMU_BIN=/path/to/qemu-system-x86_64
```

Its console goes to `chassis-vecu/build/qemu-vecu.log`, unless you set
`SERIAL_LOG`. Watch the frames with `candump vcan0`. Stop the vECU with
Ctrl-C.

`make -C chassis-vecu check` runs the build, the host tests and the code
checks. `make -C tools check` checks the step tool. It needs Python 3.11 or
later with ruff, mypy, pytest and cantools. Pass that Python as `PYTHON=`.

## Step the signals

```sh
tools/vecu-step set speed 50.00
tools/vecu-step set turn_left 1
tools/vecu-step resume
tools/vecu-step --scenario my-steps.txt
```

`tools/vecu-step` needs Python 3.11 or later. Use `python3.12 tools/vecu-step`
if your `python3` is older.

The signals are `speed` (km/h, 0 to 250), `turn_left`, `turn_right`,
`parking_brake` and `fluid_low` (0 or 1). The first `set` stops the drive
and holds every signal at its value. `resume` starts the drive from the
beginning.

Each line of a scenario file is one step: how many seconds to wait, the
signal, and the value. Blank lines and lines that start with `#` are
ignored.

```
# wait  signal     value
1       speed      50.00
0.5     turn_left  1
```

A lamp or brake change appears on the bus within about 10 ms. A new speed
appears in the next 0x100 frame, at most 110 ms later.

## What is not protected

These gaps are accepted because `vcan0` is a test bus on one person's
computer. Do not use this on a real vehicle or a shared machine.

- Any program on the host can write to `vcan0`. It can send false vehicle
  signals, send step commands, or fake a fault notice. A real vehicle bus
  would authenticate its messages.
- Any program on the host can drive the signals with step commands. That is
  what the commands are for: this ECU is a test tool. The vECU logs every
  step it applies. A real ECU would have no such command.
