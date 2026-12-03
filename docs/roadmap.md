<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# Roadmap

## Done

- Host compositor in a container: Weston with the IVI shell on the host
  GPU, shown in a host X11 window.
- Reference path: a QNX guest and a Debian guest side by side through
  QEMU's SDL display (`runbooks/qnx-probe-launch.sh`), with layer
  placement and input focus.
- D-Bus proxy: a QNX guest rendered through QEMU's `-display dbus,gl=on`
  into IVI surface 1000 at 1280x720, frames imported as dma-bufs.
- Proxy clean shutdown: SIGINT and SIGTERM end the GLib main loop
  (`g_unix_signal_add`); the proxy closes its D-Bus connections and
  removes its surface from the compositor before it exits.
- Input forwarding: the proxy passes `wl_pointer` and `wl_keyboard` events
  to QEMU through `org.qemu.Display1.Mouse` and `org.qemu.Display1.Keyboard`,
  and draws its own pointer cursor.
- Two guests side by side: a Debian guest next to the QNX guest, each with
  its own QEMU, D-Bus bus and proxy, in two scaled zones. Both surfaces
  have keyboard focus and each proxy sends keys only while the pointer is
  on its surface, so the keyboard follows the pointer
  ([running the proxy](running-the-proxy.md#7-two-guests-side-by-side)).
- Launch script: `runbooks/vcockpit.sh start | stop | status` brings the
  whole cockpit up and down, checking each step, with a log directory per
  run; verified on three consecutive clean runs. The guests start their
  content at boot from overlay disks
  ([running the proxy](running-the-proxy.md#quick-start)).
- Instrument cluster on the QNX guest: `cluster-gauge` draws speed,
  engine speed and five telltales with Screen and OpenGL ES 2 from a
  built-in drive cycle, and starts at boot.
- Telltale monitor: `telltale-monitor` reads back the QNX guest's display
  every 100 ms and reports a telltale that differs from what the gauge
  commanded, or a gauge that stops updating
  ([architecture](architecture.md#instrument-cluster-and-telltale-monitor)).
- Virtual chassis ECU: a Zephyr program in QEMU sends speed, turn lamps
  and brake status on a Linux virtual CAN bus, and `vecu-step` sets one
  signal at a time ([vecu](../vecu/README.md)). It runs on its own;
  nothing in the cockpit reads its signals yet.

## Known issues

- `proxy/meson.build` uses fixed paths to the wayland-protocols XML files
  (Ubuntu 22.04 layout); it should take them from the `wayland-protocols`
  pkg-config variable.
- `proxy/src/wayland.c` calls `memfd_create` through its x86_64 syscall
  number.
- The render node `/dev/dri/renderD128` is fixed in `proxy/src/main.c`,
  and the container device nodes are fixed in the docs and runbook.
- At start-up the proxy allocates a GBM test buffer before the first
  guest frame arrives; it is not needed once QEMU delivers frames.
- The proxy uses console 0 for every scanout; more than one console per VM
  needs per-console state in the D-Bus listener.
- Keyboard focus is lost when the compositor's window loses focus on the
  host desktop and is not restored when it regains it;
  `runbooks/keyboard-focus-watch.sh` re-applies it as a workaround.
- The Debian picture stopped updating once after about three minutes; it
  has not recurred since. See
  [running the proxy](running-the-proxy.md#known-issues).

## Later

- **Vehicle signals into the cluster** (in progress). The virtual ECU's
  CAN frames reach the QNX cluster through the Eclipse Kuksa CAN provider
  and Databroker as VSS signals and a receiver process in the QNX guest;
  a stale or missing signal is shown as a defined fail-safe state.
- **Linux guest with several surfaces.** A guest with `max_outputs=3`,
  its own Weston pinning applications to outputs, the proxy forwarding
  three scanouts, and the host placing them as navigation, infotainment and
  an overlay with the highest stacking order.
- **Linux-side content.** Navigation, infotainment and a driver-assistance
  overlay on the Linux side.
- **Frame path measurement.** Confirm whether buffers stay in GPU memory
  end to end; measure frame latency and jitter with both guests at 60 fps;
  evaluate virglrenderer's thread-synchronised fences.
- **Per-application QNX surfaces.** Needs QNX's DRM virtio graphics stack,
  which is outside the non-commercial SDP.
