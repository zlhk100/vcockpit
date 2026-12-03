#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
"""Carry vehicle signals to the QNX guest, and fault notices back to the CAN bus.

Signals: subscribes to five VSS signals in the Kuksa Databroker and sends
them as UDP datagrams to the guest. Fault notices: receives UDP datagrams
from the guest and sends each as one CAN frame.

Everything runs in one event loop; the objects it works on belong to main().
Exit status: 0 stopped by a signal, 1 start error, 2 usage error.
"""

import argparse
import asyncio
import math
import signal
import socket
import struct
import sys
import time
from collections import Counter, deque
from dataclasses import dataclass, field

import grpc
from kuksa_client.grpc import VSSClientError
from kuksa_client.grpc.aio import VSSClient

SPEED = "Vehicle.Speed"
SIGNALS = (
    SPEED,
    "Vehicle.Body.Lights.DirectionIndicator.Left.IsSignaling",
    "Vehicle.Body.Lights.DirectionIndicator.Right.IsSignaling",
    "Vehicle.Chassis.ParkingBrake.IsEngaged",
    "Vehicle.Chassis.Axle.Row1.Wheel.Left.Brake.IsFluidLevelLow",
)
SPEED_MAX = 250.0

# Datagram to the guest: magic, version, signal count, seq, clock in ns, speed
# in km/h, flags, reserved, age of each signal in ms, reserved.
DATAGRAM = struct.Struct("<IHHIQfBB5HI")
MAGIC = 0x56435631
VERSION = 1
AGE_MAX = 0xFFFE
AGE_NEVER = 0xFFFF

# Fault notice from the guest: magic, version, reserved, receiver seq, monitor
# seq, mask, reserved.
NOTICE = struct.Struct("<IHHIIH6s")
NOTICE_MAGIC = 0x56434631
NOTICE_VERSION = 1

CAN_ID_FAULT = 0x140
CAN_FRAME = struct.Struct("=IB3x8s")  # struct can_frame: id, length, padding, data
CAN_FAULT_DATA = struct.Struct("<HHB3x")  # mask, monitor seq, relay seq

MS = 1_000_000  # nanoseconds
WINDOW_NS = 5 * MS + 200_000  # at most one datagram in 5 ms, with room for timer jitter
HEARTBEAT_NS = 40 * MS  # a datagram at least every 50 ms, likewise
RELAYS_PER_SECOND = 10
SECOND_NS = 1000 * MS
BACKOFF_S = 1.0
STATUS_S = 10.0


def log(text: str) -> None:
    """Print one line."""
    print(f"forwarder: {text}", flush=True)


# ---- signals to the guest ----


@dataclass
class Snapshot:
    """The last value of each signal, and when it arrived (monotonic ns)."""

    speed: float = 0.0
    flags: int = 0
    arrived: list[int | None] = field(default_factory=lambda: [None] * len(SIGNALS))

    def update(self, name: str, value: object, now: int) -> bool:
        """Take one value. False, and nothing changes, if it is not usable."""
        if name not in SIGNALS:
            return False
        index = SIGNALS.index(name)
        if name == SPEED:
            if isinstance(value, bool) or not isinstance(value, int | float):
                return False
            if not math.isfinite(value) or not 0.0 <= value <= SPEED_MAX:
                return False
            self.speed = float(value)
        else:
            if not isinstance(value, bool):
                return False
            bit = 1 << (index - 1)
            self.flags = self.flags | bit if value else self.flags & ~bit
        self.arrived[index] = now
        return True


def age_ms(arrived: int | None, now: int) -> int:
    """The age field for a signal that arrived then."""
    if arrived is None:
        return AGE_NEVER
    return min(max(0, (now - arrived) // MS), AGE_MAX)


def pack_datagram(snapshot: Snapshot, seq: int, now: int) -> bytes:
    """The datagram for the snapshot at time now (monotonic ns)."""
    ages = [age_ms(arrived, now) for arrived in snapshot.arrived]
    return DATAGRAM.pack(
        MAGIC, VERSION, len(SIGNALS), seq, now, snapshot.speed, snapshot.flags, 0, *ages, 0
    )


def next_send(last: int, pending: bool) -> int:
    """When to send next, if the last datagram went out at last (ns)."""
    return last + (WINDOW_NS if pending else HEARTBEAT_NS)


# ---- fault notices to the CAN bus ----


@dataclass(frozen=True)
class Notice:
    """A valid fault notice."""

    monitor_seq: int
    mask: int


def parse_notice(data: bytes) -> Notice | str:
    """The notice in a datagram, or why it is not valid."""
    if len(data) != NOTICE.size:
        return "length"
    magic, version, reserved, _, monitor_seq, mask, tail = NOTICE.unpack(data)
    if magic != NOTICE_MAGIC:
        return "magic"
    if version != NOTICE_VERSION:
        return "version"
    if reserved != 0 or any(tail):
        return "reserved"
    return Notice(monitor_seq, mask)


def fault_frame(notice: Notice, relay_seq: int) -> bytes:
    """The raw CAN frame for a notice."""
    data = CAN_FAULT_DATA.pack(notice.mask, notice.monitor_seq & 0xFFFF, relay_seq & 0xFF)
    return CAN_FRAME.pack(CAN_ID_FAULT, len(data), data)


class RateBound:
    """Allows at most RELAYS_PER_SECOND events in any second."""

    def __init__(self) -> None:
        self._times: deque[int] = deque(maxlen=RELAYS_PER_SECOND)

    def allow(self, now: int) -> bool:
        """Whether an event at time now (ns) is allowed; counts it if so."""
        if len(self._times) == RELAYS_PER_SECOND and now - self._times[0] < SECOND_NS:
            return False
        self._times.append(now)
        return True


# ---- the running program ----


@dataclass(frozen=True)
class Endpoint:
    """A host and port."""

    host: str
    port: int


@dataclass
class Counts:
    """What the status line reports."""

    sent: int = 0
    send_failures: int = 0
    reconnects: int = 0
    values_ignored: int = 0
    relays: int = 0
    relay_drops: Counter[str] = field(default_factory=Counter)

    def line(self) -> str:
        """The status line."""
        reasons = ("length", "magic", "version", "reserved", "rate", "can")
        drops = " ".join(f"{reason} {self.relay_drops[reason]}" for reason in reasons)
        return (
            f"sent {self.sent}, send failures {self.send_failures}, "
            f"Databroker reconnects {self.reconnects}, values ignored {self.values_ignored}, "
            f"relays {self.relays}, relay drops {drops}"
        )


class Relay(asyncio.DatagramProtocol):
    """Sends each valid fault notice as one CAN frame."""

    def __init__(self, can: socket.socket, counts: Counts) -> None:
        self._can = can
        self._counts = counts
        self._bound = RateBound()
        self._seq = 0

    def datagram_received(self, data: bytes, addr: object) -> None:
        """Check, bound and relay one datagram."""
        del addr
        notice = parse_notice(data)
        if isinstance(notice, str):
            self._counts.relay_drops[notice] += 1
            return
        if not self._bound.allow(time.monotonic_ns()):
            self._counts.relay_drops["rate"] += 1
            return
        self._seq = (self._seq + 1) & 0xFF
        try:
            self._can.send(fault_frame(notice, self._seq))
        except OSError:
            self._counts.relay_drops["can"] += 1
            return
        self._counts.relays += 1
        log(f"fault notice mask=0x{notice.mask:04x} relayed")


class Sender:
    """Sends the snapshot to the guest."""

    def __init__(self, snapshot: Snapshot, counts: Counts, guest: Endpoint) -> None:
        self._snapshot = snapshot
        self._counts = counts
        self._guest = guest
        self._updated = asyncio.Event()
        self._seq = 0
        self._failure_logged = 0

    def notify(self) -> None:
        """A value changed or was set again."""
        self._updated.set()

    def _send(self, sock: socket.socket) -> None:
        self._updated.clear()
        self._seq = (self._seq + 1) & 0xFFFFFFFF
        now = time.monotonic_ns()
        try:
            sock.sendto(
                pack_datagram(self._snapshot, self._seq, now), (self._guest.host, self._guest.port)
            )
            self._counts.sent += 1
        except OSError as error:
            self._counts.send_failures += 1
            if now - self._failure_logged >= SECOND_NS:
                self._failure_logged = now
                log(f"send failed: {error}")

    async def run(self, sock: socket.socket) -> None:
        """Send until cancelled."""
        while True:
            self._send(sock)
            last = time.monotonic_ns()
            await asyncio.sleep((next_send(last, True) - last) / 1e9)
            left = (next_send(last, False) - time.monotonic_ns()) / 1e9
            if left > 0 and not self._updated.is_set():
                try:
                    await asyncio.wait_for(self._updated.wait(), left)
                except TimeoutError:
                    pass  # no update: the heartbeat is due


async def subscribe(
    databroker: Endpoint, snapshot: Snapshot, counts: Counts, sender: Sender
) -> None:
    """Follow the Databroker until cancelled; reconnect when it is lost."""
    up = False
    connected_before = False
    loss_logged = False
    while True:
        try:
            async with VSSClient(databroker.host, databroker.port) as client:
                async for updates in client.subscribe_current_values(SIGNALS):
                    if not up:
                        up = True
                        loss_logged = False
                        counts.reconnects += connected_before
                        connected_before = True
                        log("Databroker connected")
                    now = time.monotonic_ns()
                    for name, point in updates.items():
                        if point is None or point.value is None:
                            continue  # nothing was set yet
                        if snapshot.update(name, point.value, now):
                            sender.notify()
                        else:
                            counts.values_ignored += 1
            reason = "stream ended"
        except (VSSClientError, grpc.RpcError, OSError) as error:
            reason = type(error).__name__
        up = False
        if not loss_logged:
            loss_logged = True
            log(f"Databroker lost ({reason}), reconnecting")
        await asyncio.sleep(BACKOFF_S)


async def report(counts: Counts) -> None:
    """Print the status line until cancelled."""
    while True:
        await asyncio.sleep(STATUS_S)
        log(counts.line())


def open_can(interface: str) -> socket.socket:
    """A non-blocking raw CAN socket that receives nothing."""
    can = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    can.setblocking(False)
    can.setsockopt(socket.SOL_CAN_RAW, socket.CAN_RAW_FILTER, b"")
    can.bind((interface,))
    return can


async def forward(args: argparse.Namespace) -> int:
    """Run until SIGINT or SIGTERM."""
    loop = asyncio.get_running_loop()
    stop = asyncio.Event()
    for number in (signal.SIGINT, signal.SIGTERM):
        loop.add_signal_handler(number, stop.set)

    counts = Counts()
    snapshot = Snapshot()
    sender = Sender(snapshot, counts, args.guest)
    with (
        open_can(args.can) as can,
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as out,
    ):
        out.setblocking(False)
        transport, _ = await loop.create_datagram_endpoint(
            lambda: Relay(can, counts), local_addr=(args.relay.host, args.relay.port)
        )
        log(
            f"to {args.guest.host}:{args.guest.port}, relay on "
            f"{args.relay.host}:{args.relay.port} to {args.can}"
        )
        tasks = [
            asyncio.create_task(sender.run(out)),
            asyncio.create_task(subscribe(args.databroker, snapshot, counts, sender)),
            asyncio.create_task(report(counts)),
        ]
        stopping = asyncio.create_task(stop.wait())
        # a task that ends by itself is an error
        done, _ = await asyncio.wait([stopping, *tasks], return_when=asyncio.FIRST_COMPLETED)
        for task in (stopping, *tasks):
            task.cancel()
        await asyncio.gather(stopping, *tasks, return_exceptions=True)
        transport.close()
    log(counts.line())
    if stopping in done:
        log("stopped")
        return 0
    for task in done:
        log(f"stopped by an error: {task.exception()!r}")
    return 1


def endpoint(text: str) -> Endpoint:
    """Parse "127.0.0.1:PORT"; other hosts are refused."""
    host, _, port = text.rpartition(":")
    if host != "127.0.0.1":
        raise argparse.ArgumentTypeError("the host must be 127.0.0.1")
    if not (port.isascii() and port.isdigit()) or not 1 <= int(port) <= 65535:
        raise argparse.ArgumentTypeError("the port must be 1 to 65535")
    return Endpoint(host, int(port))


def parse_args(argv: list[str]) -> argparse.Namespace:
    """Parse the command line."""
    parser = argparse.ArgumentParser(description="Forward vehicle signals to the QNX guest.")
    for option, default, text in (
        ("--databroker", "127.0.0.1:55555", "Kuksa Databroker"),
        ("--guest", "127.0.0.1:29900", "where datagrams go"),
        ("--relay", "127.0.0.1:29901", "where fault notices arrive"),
    ):
        parser.add_argument(option, type=endpoint, default=endpoint(default), help=text)
    parser.add_argument("--can", default="vcan0", help="CAN interface for fault notices")
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    """Run the forwarder; see the module text for the exit status."""
    args = parse_args(argv)
    try:
        return asyncio.run(forward(args))
    except OSError as error:
        print(f"forwarder: start failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
