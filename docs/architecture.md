<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# Architecture

A vehicle cockpit is one screen shared by systems that must not affect each other: a safety-relevant instrument
cluster beside an infotainment stack that changes every week. Each system is built by its own team on its own
operating system, yet the integration question — does it all appear correctly on the one screen — usually waits for
vehicle hardware. vcockpit moves that question onto a desktop PC. Each system runs in its own virtual machine, each
VM renders with its own virtual GPU, and a host compositor places the finished frames into fixed zones of one
dashboard window.

This page describes the system as it runs today: what each part owns, how frames and input move, how the cockpit is
started, and what is deliberately left to other layers.

## System at a glance

```
 ┌─ QNX 8.0 guest VM ───────────────────┐   ┌─ Debian 12 guest VM ─────────────┐
 │ cluster-gauge (Screen, OpenGL ES 2)  │   │ Xorg + OpenGL demo client        │
 │   │ commanded telltale state         │   │                                  │
 │   ▼   (shared memory, read-only)     │   │                                  │
 │ telltale-monitor ── reads back the   │   │                                  │
 │   guest's composed display           │   │                                  │
 │ QNX Screen ── virtio-gpu driver      │   │ Linux graphics ── virtio-gpu     │
 └──────────────┬───────────────────────┘   └───────────────┬──────────────────┘
                │ virtio-gpu commands                        │ virtio-gpu commands
 ┌─ QEMU (QNX) ─▼────────────────────┐       ┌─ QEMU (Debian) ▼─────────────────┐
 │ virglrenderer on the host GPU     │       │ virglrenderer on the host GPU    │
 │ -display dbus,gl=on               │       │ -display dbus,gl=on              │
 └──────────────┬────────────────────┘       └───────────────┬──────────────────┘
                │ private D-Bus bus (one per VM)              │
                │ frames as dma-buf fds ▼   ▲ pointer, keys   │
 ┌─ proxy (QNX) ┴────────────────────┐       ┌─ proxy (Debian) ┴────────────────┐
 │ automotive-dbus-proxy             │       │ automotive-dbus-proxy            │
 └──────────────┬────────────────────┘       └───────────────┬──────────────────┘
                │ Wayland surface "QEMU (qemu-qnx-0)"         │ "QEMU (qemu-debian-0)"
                ▼                                             ▼
 ┌─ Host compositor (container) ──────────────────────────────────────────────────┐
 │ Weston 10 with the IVI shell and the COVESA IVI extension                     │
 │   surface 10 background · surface 2000 Debian zone · surface 1000 QNX zone    │
 │   render order 10, 2000, 1000                                                 │
 └──────────────────────────────────────┬────────────────────────────────────────┘
                                        ▼
                         one window on the host desktop (X11)

 runbooks/vcockpit.sh starts, checks and stops every box above, in order.
```

Each guest is a separate QEMU process with its own D-Bus bus and its own proxy. Nothing on the display path is
shared between the two guests except the host compositor and the host GPU.

## Who owns what

| Layer | Component | Owns | vcockpit's part |
|---|---|---|---|
| Guest | QNX 8.0 (QNX SDP 8.0 QEMU target image) | Its own windows, composed by QNX Screen into one 1280×720 output | Two programs: `cluster-gauge`, `telltale-monitor` |
| Guest | Debian 12 | Its own X server and applications, one 1920×1080 output | A boot service that starts Xorg and an OpenGL demo client |
| Virtual machine monitor | QEMU 9.2.4, unmodified upstream release, with KVM | Guest isolation, the virtual GPU, the D-Bus display interface | Command lines only |
| Display bridge | `automotive-dbus-proxy`, one process per VM | Turning each guest scanout into a host Wayland surface; forwarding input back | All of it |
| Host compositor | Weston 10, IVI shell, COVESA IVI extension 2.3.1, in a container | Placing surfaces in zones with a stacking order | Container image, a background client, an input-focus tool |
| Operation | `runbooks/vcockpit.sh` | Start, check, stop; one log directory per run | All of it |

vcockpit adds no code to QEMU, Weston, the IVI extension or either guest OS.

## Frame path

1. The guest's graphics driver sends virtio-gpu commands to QEMU's virtio-gpu device; virglrenderer executes them on
   the host GPU.
2. QEMU runs with `-display dbus,gl=on` on a D-Bus bus of its own. The proxy registers a listener on the console with
   `RegisterListener`, which gives it a private D-Bus connection to QEMU for that console.
3. QEMU calls `ScanoutDMABUF` on that connection, passing a dma-buf file descriptor with its size, stride, format and
   modifier.
4. The proxy wraps the descriptor in a `wl_buffer` with `zwp_linux_dmabuf_v1` and commits it to the surface for that
   console. It passes file descriptors, never pixels: it does not map or copy a frame.
5. `ivi-id-agent` gives the surface its IVI ID from its title, and the layer configuration places it on screen.

The proxy refuses QEMU's pixel-copy methods (`Scanout`, `Update`) with an error, so a guest that cannot provide
dma-bufs fails visibly instead of silently copying frames through the CPU.

## Input path

Pointer and keyboard events travel the other way. The host compositor delivers `wl_pointer` and `wl_keyboard` events
to the surface under the pointer; that surface's proxy forwards them to QEMU through the `org.qemu.Display1.Mouse` and
`org.qemu.Display1.Keyboard` interfaces, and QEMU injects them into the guest. Every guest surface holds keyboard
focus, and each proxy sends keys only while the pointer is on its own surface, so the keyboard follows the pointer.
The proxy draws the pointer cursor itself; no guest cursor reaches the host.

## Layout

| Surface | IVI ID | Placement |
|---|---|---|
| Background (`ivi-background`, an opaque black client) | 10 | The whole output, bottom of the stack |
| Debian guest | 2000 | Left zone |
| QNX guest | 1000 | Right zone, top of the stack |

The two zones are 16:9 and side by side, each half the output's width, centred vertically; the output size is taken
from the host display when the cockpit starts. The background surface exists because the IVI shell has no
background of its own: without an opaque surface underneath, output areas no guest covers keep stale pixels.

## Instrument cluster and telltale monitor

The QNX guest starts its cluster programs at boot. `cluster-gauge` draws a speedometer, a tachometer and six telltales
(turn left, turn right, seat belt, high beam, check engine, brake) with Screen and OpenGL ES 2, driven by a built-in 60-second
drive cycle. Each frame it publishes the telltale state it commanded as one atomic word in a shared-memory object
that only it can write.

`telltale-monitor` is a separate process. Every 100 ms it reads back the guest's composed display, classifies each
telltale as lit or dim at fixed sample points, and compares that with the commanded state. A mismatch that persists
for three checks is a fault: it is logged, checking stops, and the monitor posts a warning window over the cluster.
In this QNX guest the window manager then pauses the gauge, so the screen freezes or goes blank instead of showing the
warning ([telltale monitor](../qnx/telltale-monitor/README.md)). The monitor also reports a gauge that stops
publishing.

The monitor checks what QNX Screen composed inside the guest. It does not see the host compositor's output.

The cluster code is developed following ASIL-B-oriented practices, with a C coding standard enforced by a
`make check` gate ([coding standard](coding-standard.md)); it is not certified.

## Starting and stopping

`runbooks/vcockpit.sh start` brings the cockpit up in order, checking each step before the next: the compositor
container and its background surface; one D-Bus bus per guest; both QEMUs; both proxies; then placement, input focus
and a check that both surfaces receive frames. The guests boot from overlay disks with `-snapshot`, so a run never
changes them, and start their content at boot without a login. Every process logs into a directory per run.
`status` reports what is running, and `stop` takes everything down in reverse order.

## Boundaries

- **Isolation is the hypervisor's job.** Each guest is a separate QEMU/KVM process; the compositor only arranges
  buffers it is given. vcockpit makes no isolation claim beyond what the hypervisor provides, and none for two guests
  sharing one host GPU.
- **Not a safety-certified design.** The telltale monitor shows the shape of an independent check on what is
  displayed; it is not a qualified safety mechanism.
- **One tested machine.** Everything has run on one Ubuntu 22.04 host with an AMD GPU ([README](../README.md#tested-setup)).

## Design decisions

| Decision | Reason |
|---|---|
| One hypervisor, QEMU, for every guest | The x86 QNX QEMU target image used here boots through PC firmware, which QEMU provides; one VMM keeps both guests on the same display path. |
| The display bridge is a separate process | A fault in the display path must not stop the hypervisor. |
| One proxy and one D-Bus bus per VM | QEMU exposes one D-Bus display per instance; several clients would compete for it, and a shared bus would couple the guests. |
| Weston with the IVI shell as host compositor | Layout is set in pixel coordinates per surface and layer. `agl-compositor` assigns roles (fullscreen, split, float) rather than coordinates, which does not give a fixed multi-zone layout without custom policy. |
| QNX contributes one pre-composed surface | The graphics stack in the non-commercial QNX SDP composes all QNX windows into one output; per-application output needs the newer DRM virtio stack. |
| The telltale monitor is its own process, reading the display back | A check that reads what was drawn, rather than what was intended, catches rendering faults the gauge cannot see in itself. |
| Keyboard follows the pointer | The proxy owns its VM's surface and receives pointer enter and leave events for it. |
| Viewing through a host X11 window | Weston's x11 backend with the host GPU. Remote streaming is a later step. |

## Open questions

- Whether each VM's rendering should move into a separate `vhost-user-gpu` process, for isolation between guests that
  share the host GPU.
- Whether the frame path is zero-copy end to end. The proxy itself never copies; what QEMU and the compositor do with
  the buffers has not yet been measured ([roadmap](roadmap.md)).
- A warning path that does not depend on the guest's own compositor, for example a host-side warning layer placed
  above every guest surface.
