# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
"""Tests of encoding, validation, pacing and the relay; no network is needed."""

import argparse
import asyncio
import math
import socket
import struct
import sys
import time
from itertools import pairwise
from pathlib import Path
from typing import cast

import cantools
import pytest

sys.path.insert(0, str(Path(__file__).parents[1]))

import vss_forwarder as fw

DBC = Path(__file__).parents[2] / "can" / "vcockpit-chassis.dbc"
NOW = 5_000_000_000


def filled() -> fw.Snapshot:
    """Every signal received, 0 to 4 ms before NOW."""
    snapshot = fw.Snapshot()
    values: list[object] = [123.5, True, False, True, True]
    for i, (name, value) in enumerate(zip(fw.SIGNALS, values, strict=True)):
        assert snapshot.update(name, value, NOW - i * fw.MS)
    return snapshot


def test_datagram_offsets() -> None:
    data = fw.pack_datagram(filled(), 0x01020304, NOW)
    assert len(data) == 40
    assert data[0:4] == bytes([0x31, 0x56, 0x43, 0x56])
    assert struct.unpack_from("<HH", data, 4) == (1, 5)
    assert struct.unpack_from("<I", data, 8) == (0x01020304,)
    assert struct.unpack_from("<Q", data, 12) == (NOW,)
    assert struct.unpack_from("<f", data, 20) == (123.5,)
    assert data[24] == 0b1101
    assert data[25] == 0
    assert struct.unpack_from("<5H", data, 26) == (0, 1, 2, 3, 4)
    assert data[36:40] == bytes(4)


def test_datagram_before_any_value() -> None:
    data = fw.pack_datagram(fw.Snapshot(), 1, NOW)
    assert struct.unpack_from("<5H", data, 26) == (0xFFFF,) * 5
    assert data[20:26] == bytes(6)


@pytest.mark.parametrize(
    ("arrived", "age"),
    [
        (None, 0xFFFF),
        (NOW, 0),
        (NOW + 1, 0),
        (NOW - fw.MS + 1, 0),
        (NOW - fw.MS, 1),
        (NOW - 65533 * fw.MS, 65533),
        (NOW - 65534 * fw.MS, 0xFFFE),
        (NOW - 65535 * fw.MS, 0xFFFE),
        (NOW - 10**12, 0xFFFE),
    ],
)
def test_age(arrived: int | None, age: int) -> None:
    assert fw.age_ms(arrived, NOW) == age


@pytest.mark.parametrize(
    ("name", "value"),
    [
        ("Vehicle.Other", True),
        (fw.SPEED, math.nan),
        (fw.SPEED, math.inf),
        (fw.SPEED, -0.1),
        (fw.SPEED, 250.1),
        (fw.SPEED, True),
        (fw.SPEED, "50"),
        (fw.SPEED, None),
        (fw.SIGNALS[1], 1),
        (fw.SIGNALS[1], "true"),
        (fw.SIGNALS[1], None),
    ],
)
def test_unusable_value_changes_nothing(name: str, value: object) -> None:
    snapshot = filled()
    assert not snapshot.update(name, value, NOW + 1)
    assert snapshot == filled()


def test_flag_bits_set_and_clear() -> None:
    for i, name in enumerate(fw.SIGNALS[1:]):
        snapshot = fw.Snapshot()
        assert snapshot.update(name, True, NOW) and snapshot.flags == 1 << i
        assert snapshot.update(name, False, NOW) and snapshot.flags == 0


def test_window_and_heartbeat() -> None:
    assert fw.next_send(NOW, True) - NOW >= 5 * fw.MS
    assert fw.next_send(NOW, True) - NOW < 6 * fw.MS
    assert fw.next_send(NOW, False) - NOW < 50 * fw.MS


class RecordingSocket:
    """Stands in for a UDP or CAN socket and records what is sent."""

    def __init__(self, error: OSError | None = None) -> None:
        self.sent: list[tuple[int, bytes]] = []
        self.error = error

    def sendto(self, data: bytes, address: tuple[str, int]) -> None:
        assert address == ("127.0.0.1", 29900)
        self.send(data)

    def send(self, data: bytes) -> None:
        if self.error is not None:
            raise self.error
        self.sent.append((time.monotonic_ns(), data))


def test_burst_is_coalesced_and_silence_is_filled() -> None:
    async def scenario(sock: RecordingSocket) -> None:
        snapshot = fw.Snapshot()
        sender = fw.Sender(snapshot, fw.Counts(), fw.Endpoint("127.0.0.1", 29900))
        task = asyncio.create_task(sender.run(cast(socket.socket, sock)))
        for i in range(20):
            snapshot.update(fw.SIGNALS[1], i % 2 == 0, time.monotonic_ns())
            sender.notify()
            await asyncio.sleep(0.001)
        await asyncio.sleep(0.2)
        task.cancel()

    sock = RecordingSocket()
    asyncio.run(scenario(sock))
    times = [t for t, _ in sock.sent]
    gaps = [b - a for a, b in pairwise(times)]
    assert min(gaps) >= 5 * fw.MS
    seqs = [struct.unpack_from("<I", data, 8)[0] for _, data in sock.sent]
    assert seqs == list(range(1, len(seqs) + 1))
    assert 6 <= len(seqs) <= 14


def test_send_failure_is_counted() -> None:
    async def scenario(counts: fw.Counts) -> None:
        sender = fw.Sender(fw.Snapshot(), counts, fw.Endpoint("127.0.0.1", 29900))
        sock = RecordingSocket(OSError("no route"))
        task = asyncio.create_task(sender.run(cast(socket.socket, sock)))
        await asyncio.sleep(0.1)
        task.cancel()

    counts = fw.Counts()
    asyncio.run(scenario(counts))
    assert counts.sent == 0 and counts.send_failures >= 2


def notice_bytes(**change: object) -> bytes:
    fields: dict[str, object] = {
        "magic": 0x56434631,
        "version": 1,
        "reserved": 0,
        "seq": 3,
        "monitor_seq": 0x12345,
        "mask": 0x4020,
        "tail": bytes(6),
    }
    fields.update(change)
    return struct.pack("<IHHIIH6s", *fields.values())


def test_notice_valid() -> None:
    data = notice_bytes()
    assert len(data) == 24 and data[0:4] == bytes([0x31, 0x46, 0x43, 0x56])
    assert fw.parse_notice(data) == fw.Notice(0x12345, 0x4020)


@pytest.mark.parametrize(
    ("data", "reason"),
    [
        (b"", "length"),
        (notice_bytes()[:-1], "length"),
        (notice_bytes() + b"\0", "length"),
        (notice_bytes(magic=0x56435631), "magic"),
        (notice_bytes(version=2), "version"),
        (notice_bytes(version=0), "version"),
        (notice_bytes(reserved=1), "reserved"),
        (notice_bytes(tail=b"\0\0\0\0\0\1"), "reserved"),
        (notice_bytes(tail=b"\1\0\0\0\0\0"), "reserved"),
    ],
)
def test_notice_rejected(data: bytes, reason: str) -> None:
    assert fw.parse_notice(data) == reason
    counts = fw.Counts()
    can = RecordingSocket()
    fw.Relay(cast(socket.socket, can), counts).datagram_received(data, None)
    assert can.sent == [] and counts.relay_drops == {reason: 1}


def test_rate_bound() -> None:
    bound = fw.RateBound()
    assert [bound.allow(NOW + i) for i in range(50)] == [True] * 10 + [False] * 40
    assert not bound.allow(NOW + fw.SECOND_NS - 1)
    assert bound.allow(NOW + fw.SECOND_NS)
    assert bound.allow(NOW + fw.SECOND_NS + 1)
    assert not bound.allow(NOW + fw.SECOND_NS + 1)


def test_relay_bounds_a_burst_and_counts_the_rest() -> None:
    counts = fw.Counts()
    can = RecordingSocket()
    relay = fw.Relay(cast(socket.socket, can), counts)
    for _ in range(50):
        relay.datagram_received(notice_bytes(), None)
    assert len(can.sent) == counts.relays == 10
    assert counts.relay_drops == {"rate": 40}


def test_relay_counts_a_can_failure() -> None:
    counts = fw.Counts()
    can = RecordingSocket(OSError("buffer full"))
    fw.Relay(cast(socket.socket, can), counts).datagram_received(notice_bytes(), None)
    assert counts.relays == 0 and counts.relay_drops == {"can": 1}


def test_can_frame_matches_the_definition() -> None:
    database = cantools.database.load_file(str(DBC))
    assert isinstance(database, cantools.database.can.Database)
    frame = fw.fault_frame(fw.Notice(0x12345, 0x6020), 0x107)
    can_id, length, data = struct.unpack("=IB3x8s", frame)
    message = database.get_message_by_name("VECU_CockpitFault")
    assert len(frame) == 16 and can_id == message.frame_id and length == message.length
    assert message.decode(data) == {"FaultMask": 0x6020, "MonitorSeq": 0x2345, "RelaySeq": 7}


def test_endpoint() -> None:
    assert fw.endpoint("127.0.0.1:29900") == fw.Endpoint("127.0.0.1", 29900)
    for text in ("0.0.0.0:1", "localhost:1", "127.0.0.1", "127.0.0.1:0", "127.0.0.1:65536",
                 "127.0.0.1:x", ":1", ""):  # fmt: skip
        with pytest.raises(argparse.ArgumentTypeError):
            fw.endpoint(text)


def test_status_line_names_every_drop_reason() -> None:
    counts = fw.Counts()
    counts.relay_drops["rate"] = 3
    line = counts.line()
    assert "rate 3" in line and "length 0" in line and "can 0" in line
