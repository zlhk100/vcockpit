<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# Why a virtual ECU

## Why

A component can only be tested as far as its inputs exist. An instrument cluster's inputs are other ECUs: speed from a
chassis controller, turn lamps from a body controller, brake status from the brakes, all arriving on a vehicle bus.
Those ECUs, the wiring between them and the test benches that host them arrive late, so the cluster's real
integration questions wait for hardware. What does it show when a signal arrives malformed? When a signal stops? Does
anyone learn that the display went wrong?

Chip design solved the same problem long ago: software teams start on a virtual prototype of the chip, months before
the silicon exists, and find their integration bugs there. vcockpit applies that idea to the cockpit. Next to the QNX
and Linux guests, a third virtual machine runs a real ECU program on a real-time OS and sends real CAN frames. The
cluster receives them through open vehicle middleware, on one PC, before any bench exists. Virtual-ECU platforms
already do this for ECU software; vcockpit adds the display end, following each signal to the pixels the driver sees
and checking it there.

## What it is

![From a CAN frame to a telltale and back, on one PC](images/vecu-diagram.svg)

- **Virtual chassis ECU:** a Zephyr RTOS program in its own QEMU virtual machine, with an emulated CAN controller. It
  sends speed, turn lamps and brake status as CAN frames on `vcan0`, a Linux virtual CAN bus that test tools can also
  join.
- **Eclipse Kuksa, used as released:** its CAN provider turns frames into standard VSS signal names; its Databroker
  keeps the latest value of each signal.
- **Forwarder:** a small host process that subscribes to the Databroker and sends the signals into the QNX guest.
- **QNX guest:** `vehicle-receiver` checks every field and marks a signal stale after 300 ms; `cluster-gauge` shows
  the signals, or a defined fail-safe when they are lost; `telltale-monitor` reads the composed display back and
  compares it with what the gauge commanded.
- **Back to the ECU:** a fault the monitor finds travels back as a CAN frame, so the signal source learns what the
  cockpit detected.
- **One command** starts and stops all of it, display path included
  ([with the cockpit](../vecu/README.md#with-the-cockpit)).

The [architecture page](architecture.md#vehicle-signals-from-a-virtual-ecu) gives the signals and the fail-safe
rules, and [how a CAN frame leaves a virtual ECU](virtual-can.md) follows one frame through QEMU.

## How it extends

The virtual ECU is a starting point for developing the cockpit the way the vehicle's software is meant to be
developed: shift-left, in an environment whose building blocks match the vehicle's, so that defects are found while
they are cheap and iterations do not queue for a bench.

- **More ECUs and signals:** each new ECU is another program on the same bus; the CAN definition and the VSS mapping
  grow, and the receiver's validate-then-publish pattern carries over.
- **Scenarios as regression tests:** the scripted signal steps and the checks run today from the command line can run
  on every change, as a verification gate before any hardware is involved.
- **Recorded drives:** CAN logs recorded from a vehicle could be replayed onto the virtual bus.
- **Cloud hosts:** the same virtual machines and containers on a cloud machine with a GPU, so a team shares one
  cockpit build.
- **Swap virtual for real, one piece at a time:** a CAN adapter in place of the virtual bus brings a bench ECU in; the
  QNX guest moves to an automotive SoC; the virtual ECU is replaced by production ECU software on a target-accurate
  simulator. Each step is meant to leave the rest of the stack, and its tests, as they are.

## Limits today

Timing is not the vehicle's: the virtual ECU runs under instruction emulation, and the virtual bus
has no arbitration or bit timing. Every hop is unauthenticated on one host; a vehicle would use authenticated messages
such as SecOC. It is a development environment, not a qualified test tool.
