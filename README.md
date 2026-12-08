<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# vcockpit

A vehicle cockpit is one screen that shows the work of several systems
which must stay isolated from each other: a safety-relevant instrument
cluster next to an infotainment stack that is updated weekly. The display
is where they meet, so the display path decides whether the isolation
survives. vcockpit is a proof of concept that composes the output of
separate virtual machines into one dashboard on a desktop PC, so that
software for that dashboard can be developed and integrated before the
vehicle hardware exists.

Each guest VM renders with its own virtual GPU. Its frames leave QEMU as
dma-buf file descriptors, a small proxy process hands them to a host
compositor as Wayland surfaces, and the compositor places each surface in
a fixed zone of the dashboard with an explicit stacking order.

The cluster can be driven by a virtual ECU instead of a built-in drive
cycle. A Zephyr guest sends speed, turn lamps and brake status on a Linux
virtual CAN bus; Eclipse Kuksa turns the frames into VSS signals; a
receiver in the QNX guest checks every signal before the gauge shows it,
and the cluster shows a defined fail-safe state when signals stop. A fault
the telltale monitor finds is reported back to the ECU on the same bus.

> **Status: work in progress.** A QNX guest and a Debian guest render live
> side by side in the host compositor, each through its own D-Bus proxy,
> and the proxies forward keyboard and mouse input to the guest under the
> pointer. One script, `runbooks/vcockpit.sh`, starts and stops the whole
> cockpit; the guests start their content at boot. With
> `VCOCKPIT_VECU=1` the same script also starts the virtual ECU and its
> signal path, and the QNX cluster shows the ECU's signals. See
> [docs/running-the-proxy.md](docs/running-the-proxy.md#quick-start),
> [vecu/README.md](vecu/README.md#with-the-cockpit) and
> [docs/roadmap.md](docs/roadmap.md).

## How it works

```
 QNX guest (QNX Screen, gpu_virtio)
        │ virtio-gpu commands
        ▼
 QEMU  ─ virtio-gpu-gl-pci, max_outputs=1 ─ virglrenderer on host GPU
        │ -display dbus,gl=on
        │ D-Bus peer-to-peer connection, one per console:
        │   ScanoutDMABUF(fd, w, h, stride, fourcc, modifier)
        ▼
 automotive-dbus-proxy        (separate process from QEMU)
        │ zwp_linux_dmabuf_v1 → wl_buffer → wl_surface.commit
        │ surface title "QEMU (qemu-qnx-0)"
        ▼
 Weston, IVI shell, in a container
   ivi-id-agent: title "QEMU (qemu-qnx-0)" → IVI surface 1000
   LayerManagerControl: surface → layer → zone, render order
        │ x11-backend
        ▼
 Window on the host desktop
```

The proxy passes file descriptors, not pixels: it never maps or copies a
frame. It runs as its own process so that a fault in the display path
does not take the hypervisor down with it.

Vehicle signals take a separate path into the same QNX guest:

```
 Zephyr vECU in QEMU (TCG) ─ emulated Kvaser PCI CAN card
        │ QEMU can-bus ─ can-host-socketcan
        ▼
 vcan0 (Linux virtual CAN bus)
        ▼
 Kuksa CAN provider ─► Kuksa Databroker (containers, 127.0.0.1 only)
        ▼
 forwarder (host) ─ UDP ─► vehicle-receiver (QNX guest)
        │ shared memory, read-only to the gauge
        ▼
 cluster-gauge ─► telltale-monitor ─ fault word ─► back to the vECU as CAN 0x140
```

The gauge itself opens no socket. [Why a virtual ECU](docs/virtual-ecu.md)
explains what this is for; the
[architecture page](docs/architecture.md#vehicle-signals-from-a-virtual-ecu)
gives the signals and the fail-safe rules, and
[how a CAN frame leaves a virtual ECU](docs/virtual-can.md) follows one
frame through QEMU.

## Repository layout

| Path | Contents |
|---|---|
| [`proxy/`](proxy/) | `automotive-dbus-proxy`: QEMU D-Bus display listener to Wayland surface bridge (C, Meson) |
| [`compositor/`](compositor/) | Container image for the host compositor: Weston 10 with the COVESA IVI extension 2.3.1, plus `ivi-input-set` for input focus |
| [`runbooks/`](runbooks/) | `vcockpit.sh`: start, stop and check the whole cockpit through the proxies; `keyboard-focus-watch.sh`: keyboard focus after host focus changes; `qnx-probe-launch.sh`: QNX and Debian side by side through QEMU's SDL display (the reference path the proxy replaces) |
| [`guest/debian/`](guest/debian/) | cloud-init template for the Debian test guest |
| [`qnx/`](qnx/) | Programs for the QNX guest: [`cluster-gauge`](qnx/cluster-gauge/), an instrument cluster drawn with Screen and OpenGL ES 2 (C, QNX SDP 8.0) |
| [`qnx/telltale-monitor/`](qnx/telltale-monitor/) | `telltale-monitor`: checks the telltales on the composed display against the state the gauge commands, and posts a warning on a mismatch (C, QNX SDP 8.0) |
| [`qnx/vcockpit-state/`](qnx/vcockpit-state/) | `vcockpit-state`: prints the telltale state the gauge commands, the vehicle signals it reads and the monitor's faults, once or sampled to a file (C, QNX SDP 8.0) |
| [`qnx/vehicle-receiver/`](qnx/vehicle-receiver/) | `vehicle-receiver`: receives vehicle signals from the host over UDP, checks every field, marks stale signals and publishes them for the gauge; reports the monitor's faults back to the host (C, QNX SDP 8.0) |
| [`vecu/`](vecu/) | Virtual chassis ECU: a Zephyr program in QEMU that sends vehicle signals on a Linux virtual CAN bus, and `vecu-step`, a host tool that steps them. `forwarder/` carries its signals from the Kuksa Databroker to the QNX guest |
| [`docs/`](docs/) | [Codelab: QNX 8.0 graphics from QEMU into a Wayland compositor](docs/codelab.md), [architecture](docs/architecture.md), [why a virtual ECU](docs/virtual-ecu.md), [how a CAN frame leaves a virtual ECU](docs/virtual-can.md), [running the proxy](docs/running-the-proxy.md), [QNX guest setup](docs/qnx-guest.md), [pitfalls and fixes](docs/findings.md), [roadmap](docs/roadmap.md) |
| [`docs/coding-standard.md`](docs/coding-standard.md) | C coding standard for code vcockpit owns, and the `make check` gate that enforces it |

## Tested setup

Everything here has been run on one machine only:

- Ubuntu 22.04 host with an AMD RDNA3 GPU
- QEMU 9.2.4, an unmodified upstream release, built from source with the
  SDL and D-Bus displays and OpenGL support, linked against
  virglrenderer 1.3.0
- SDL2 2.28.5 built from source with only the Wayland video driver (X11
  disabled); the reference runbook has been run with this build
- Docker, with the host X11 socket and the GPU device nodes passed into
  the compositor container
- QNX SDP 8.0 QEMU target image (QSTI), installed through QNX Software
  Center under your own licence; it is not part of this repository
- Debian 12 cloud image for the second guest of the reference runbook
- For the virtual ECU: Zephyr v4.5.0 with Zephyr SDK 1.0.1 (board
  `qemu_x86`, run under QEMU's instruction emulation); the Linux `vcan`
  module; Eclipse Kuksa CAN provider 0.5.1 and Databroker 0.7.1, as
  released, pulled by digest; Python 3.11 or later with `kuksa-client`
  0.6.0 for the forwarder

Device paths (`/dev/dri/card1`, `/dev/dri/renderD128`) and the default
locations of QEMU and the QNX image are those of the test machine. The
runbook takes them from environment variables; see the top of
[`runbooks/qnx-probe-launch.sh`](runbooks/qnx-probe-launch.sh).

## Quick start

```bash
# 1. Host compositor image
docker build -t automotive-dash-platform:latest compositor/

# 2. Proxy
meson setup build proxy && ninja -C build
```

The runbook uses `automotive-dash-platform:latest`, the image built
above; set `DOCKER_IMAGE` to use another tag.
Then follow [docs/running-the-proxy.md](docs/running-the-proxy.md) to
start the compositor, a QNX guest with `-display dbus,gl=on`, and the
proxy. For the virtual ECU, follow
[vecu/README.md](vecu/README.md#build-and-run), then
[With the cockpit](vecu/README.md#with-the-cockpit).

## Related work

- [qemu-display](https://gitlab.com/marcandre.lureau/qemu-display):
  Rust crates for QEMU's D-Bus display, with a GTK 4 viewer and VNC and
  RDP servers. It is the general-purpose client for `-display dbus`;
  vcockpit's proxy is narrower, and exists to place each guest scanout as
  a numbered IVI surface for a fixed, policy-driven layout.
- [QEMU D-Bus display interface](https://qemu.org/docs/master/interop/dbus-display.html):
  the protocol the proxy implements the listener side of.
- [COVESA wayland-ivi-extension](https://github.com/COVESA/wayland-ivi-extension):
  the IVI controller, layer management API and `LayerManagerControl` used
  by the compositor.

## Licence

Code is licensed under [GPL-2.0-or-later](LICENSES/GPL-2.0-or-later.txt).
Documentation is licensed under [CC BY 4.0](LICENSES/CC-BY-4.0.txt). Each
file carries an SPDX identifier.

Developed with AI assistance (Claude, with Gemini as a cross-reviewer).
