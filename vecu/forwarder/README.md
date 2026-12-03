<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# Forwarder

A host program that connects the virtual ECU to the QNX guest:

- **Signals.** It subscribes to five VSS signals in the Kuksa Databroker and
  sends them to the guest as UDP datagrams. A datagram goes out on every
  update, never two within 5 ms, and at least every 50 ms. Each carries the
  age of every signal, so the guest can tell old values from new ones.
- **Fault notices.** It receives UDP datagrams from the guest and sends each
  as CAN frame 0x140, at most 10 per second. Anything that is not exactly a
  fault notice is dropped and counted.

If the Databroker goes away, the forwarder logs it once, tries again every
second and keeps sending with growing ages.

## Start everything by hand

You need `vcan0` ([vECU README](../README.md#build-and-run)), the Kuksa
containers, Python 3.11 or later with `kuksa-client==0.6.0`, and a QNX guest
whose QEMU has this network option:

```
-netdev user,id=net0,hostfwd=tcp:127.0.0.1:2223-:22,hostfwd=udp:127.0.0.1:29900-:29900
```

Start in this order:

1. The Databroker. First wait until `ss -tan 'sport = :55555'` lists no
   connection: after a stop the port stays busy for about a minute.
2. The CAN provider, once the Databroker listens on 127.0.0.1:55555. It does
   not retry. Both commands are in the [vECU README](../README.md#kuksa).
3. The forwarder, from this directory:

   ```sh
   python3 vss_forwarder.py
   ```

4. In the guest: the [vehicle receiver](../../qnx/vehicle-receiver/README.md),
   then `cluster-gauge --source vehicle`, then `telltale-monitor` once the
   gauge is on screen.
5. The vECU: `make -C ../chassis-vecu run`.

## Options and output

| Option | Default | Meaning |
|---|---|---|
| `--databroker HOST:PORT` | `127.0.0.1:55555` | Kuksa Databroker |
| `--guest HOST:PORT` | `127.0.0.1:29900` | where signal datagrams go |
| `--relay HOST:PORT` | `127.0.0.1:29901` | where fault notices arrive |
| `--can NAME` | `vcan0` | CAN interface for fault notices |

The host must be 127.0.0.1. SIGINT or SIGTERM stops it.

```
forwarder: Databroker connected
forwarder: Databroker lost (stream ended), reconnecting
forwarder: fault notice mask=0x0020 relayed
forwarder: sent 245, send failures 0, Databroker reconnects 0, values ignored 0, relays 11, relay drops length 3 magic 1 version 1 reserved 2 rate 40 can 0
```

The last line appears every 10 s.

`make check` runs ruff, mypy and pytest, following the
[Python coding rules](../../docs/coding-standard-python.md). Pass a Python
with the tools as `PYTHON=`.

## What is not protected

- The datagrams are not signed. Any program on this computer can send false
  vehicle signals to port 29900. The receiver checks every field, but it
  cannot tell who sent a well-formed datagram.
- Any program on this computer can send a false fault notice to port 29901.
  The vECU only logs it, at most 10 per second.

Both are accepted because the ports are open only on 127.0.0.1. Do not use
this on a shared machine or a real vehicle.
