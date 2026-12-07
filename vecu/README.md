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

With the Kuksa CAN provider and Databroker, the [forwarder](forwarder/README.md) and the QNX
[vehicle receiver](../qnx/vehicle-receiver/README.md), its signals drive the cluster. [With the cockpit](#with-the-cockpit) starts all of them with one command;
their READMEs give the order to start them by hand.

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
| 0x140 | to the vECU | cockpit fault notice (bits 0-5 telltale, 13 commanded state invalid, 14 gauge not updating) | by whatever reports the fault |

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

## Kuksa

[Eclipse Kuksa](https://eclipse-kuksa.github.io/kuksa-website/) gives vehicle
signals standard names, called VSS (Vehicle Signal Specification) names. Two
of its programs run here, each in a container:

- The **CAN provider** reads the vECU's frames from `vcan0` and turns them
  into VSS signals. `kuksa/vss_dbc.json` says which CAN signal becomes which
  VSS signal.
- The **Databroker** keeps the latest value of each signal and tells its
  subscribers about every update.

| VSS signal | From CAN signal |
|---|---|
| `Vehicle.Speed` (km/h) | `VehicleSpeed` |
| `Vehicle.Body.Lights.DirectionIndicator.Left.IsSignaling` | `TurnLampLeft` |
| `Vehicle.Body.Lights.DirectionIndicator.Right.IsSignaling` | `TurnLampRight` |
| `Vehicle.Chassis.ParkingBrake.IsEngaged` | `ParkingBrakeEngaged` |
| `Vehicle.Chassis.Axle.Row1.Wheel.Left.Brake.IsFluidLevelLow` | `BrakeFluidLow` |

Start both from this directory, with `vcan0` up. Two rules apply:

1. Before you start the Databroker, wait until
   `ss -tan 'sport = :55555'` lists no connection, only its header line.
   Right after a stop, the port can still be in use, and the Databroker then
   exits with "Address in use".
2. Start the CAN provider only when the Databroker listens on
   127.0.0.1:55555. Check with `ss -ltn 'sport = :55555'`. The provider does
   not retry: if nothing listens, it exits.

Start the Databroker:

```sh
docker run -d --name vcockpit-databroker --network host -v "$PWD/kuksa:/vcockpit/kuksa:ro" -v "$PWD/can:/vcockpit/can:ro" ghcr.io/eclipse-kuksa/kuksa-databroker:0.7.1@sha256:529d8c6d3cc223362667672978bcb8f92c4d356b25aedd336e7a2e004d7279bd --address 127.0.0.1 --insecure
```

When it listens, start the CAN provider:

```sh
docker run -d --name vcockpit-can-provider --network host -v "$PWD/kuksa:/vcockpit/kuksa:ro" -v "$PWD/can:/vcockpit/can:ro" ghcr.io/eclipse-kuksa/kuksa-can-provider/can-provider:0.5.1@sha256:41f5abffe30be4dd0bf6d82f28ca149d327e2d6de8619b562a12035a30da0c8e --config /vcockpit/kuksa/can-provider.ini --use-socketcan --no-val2dbc
```

Subscribe from Python 3.11 or later with `pip install kuksa-client==0.6.0`:

```python
from kuksa_client.grpc import VSSClient

with VSSClient("127.0.0.1", 55555) as client:
    for updates in client.subscribe_current_values(["Vehicle.Speed"]):
        print(updates["Vehicle.Speed"])
```

The first update is the value the Databroker already has. Its `value` is
`None` if no frame has arrived yet. After that, every frame gives an update, even if the
value did not change.

Stop both:

```sh
docker stop vcockpit-can-provider vcockpit-databroker
docker rm vcockpit-can-provider vcockpit-databroker
```

`make -C kuksa vss` copies the VSS file out of the Databroker image.
`make -C kuksa check` then checks the mapping against it. Pass a Python with
ruff, mypy, pytest and cantools as `PYTHON=`.

The Databroker runs without encryption (TLS) and without access tokens, so
it does not check who connects. Any program on the host can read or change
every signal. This gap is accepted because the Databroker listens only on
127.0.0.1, which other machines cannot reach. Keep `--address 127.0.0.1`:
without it, the image listens on every network interface.

## With the cockpit

`runbooks/vcockpit.sh` starts the cockpit
([quick start](../docs/running-the-proxy.md#quick-start)) and, with
`VCOCKPIT_VECU=1`, this signal path as well. You need:

- `vcan0`, created as in [Build and run](#build-and-run)
- both Kuksa images, pulled once by digest; the script never pulls them:

  ```sh
  docker pull ghcr.io/eclipse-kuksa/kuksa-databroker:0.7.1@sha256:529d8c6d3cc223362667672978bcb8f92c4d356b25aedd336e7a2e004d7279bd
  docker pull ghcr.io/eclipse-kuksa/kuksa-can-provider/can-provider:0.5.1@sha256:41f5abffe30be4dd0bf6d82f28ca149d327e2d6de8619b562a12035a30da0c8e
  ```
- the vECU, built as in [Build and run](#build-and-run)
- Python 3.11 or later with `kuksa-client==0.6.0`, named with `VECU_PYTHON`
- a QNX guest disk with the autostart
  ([the QNX guest](../docs/qnx-guest.md#autostart-overlay))
- to watch the bus, `candump` from can-utils (`sudo apt install can-utils`)
- to run commands in the QNX guest, such as pausing the gauge or recording
  the shared state with [`vcockpit-state`](../qnx/vcockpit-state/README.md#from-the-host-over-ssh),
  key login over SSH
  ([command path into the guest](../docs/qnx-guest.md#command-path-into-the-guest))

From the top directory of the repository:

```sh
VCOCKPIT_VECU=1 VECU_PYTHON=/path/to/python runbooks/vcockpit.sh start
runbooks/vcockpit.sh vecu-stop
runbooks/vcockpit.sh vecu-start
runbooks/vcockpit.sh stop
```

`start` ends when the cluster shows valid vehicle signals. If something is
missing, it stops with the reason. After a stop, the next start may wait up
to 90 seconds for port 55555. `vecu-stop` stops only the vECU, so the cluster
shows that its signals are lost; `vecu-start` starts it again.

`VCOCKPIT_GAUGE=fault-injection` (with `VCOCKPIT_VECU=1`) uses the
[fault-injection image](../docs/qnx-guest.md#fault-injection-image). Both the
launcher's log and `status` name the gauge build.

The run directory gets four more logs: `qemu-vecu.log` (the vECU's console),
`forwarder.log`, and, when `stop` runs, `can-provider.log` and
`databroker.log`. `runbooks/vcockpit.sh --help` lists every setting.

## What is not protected

These gaps are accepted because `vcan0` is a test bus on one person's
computer. Do not use this on a real vehicle or a shared machine.

- Any program on the host can write to `vcan0`. It can send false vehicle
  signals, send step commands, or fake a fault notice. A real vehicle bus
  would authenticate its messages.
- Any program on the host can drive the signals with step commands. That is
  what the commands are for: this ECU is a test tool. The vECU logs every
  step it applies. A real ECU would have no such command.
