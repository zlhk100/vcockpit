# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
"""The CAN definition has the frames and signal layouts of the vECU."""

from pathlib import Path

import cantools

DBC = Path(__file__).parents[2] / "can" / "vcockpit-chassis.dbc"

# frame: (id, dlc, {signal: (start bit, length, factor, minimum, maximum)})
Layout = dict[str, tuple[int, int, float, float, float]]
FRAMES: dict[str, tuple[int, int, Layout]] = {
    "VECU_Speed": (0x100, 8, {"VehicleSpeed": (0, 16, 0.01, 0, 250)}),
    "VECU_Lamps": (0x110, 8, {"TurnLampLeft": (0, 1, 1, 0, 1), "TurnLampRight": (1, 1, 1, 0, 1)}),
    "VECU_Brake": (
        0x120,
        8,
        {"ParkingBrakeEngaged": (0, 1, 1, 0, 1), "BrakeFluidLow": (1, 1, 1, 0, 1)},
    ),
    "VECU_Step": (
        0x300,
        8,
        {
            "StepCmd": (0, 8, 1, 1, 2),
            "StepSignal": (8, 8, 1, 0, 5),
            "StepValue": (16, 16, 1, 0, 25000),
            "StepSeq": (32, 8, 1, 0, 255),
        },
    ),
    "VECU_CockpitFault": (
        0x140,
        8,
        {
            "FaultMask": (0, 16, 1, 0, 65535),
            "MonitorSeq": (16, 16, 1, 0, 65535),
            "RelaySeq": (32, 8, 1, 0, 255),
        },
    ),
}


def test_frames_and_signals() -> None:
    db = cantools.database.load_file(DBC)
    assert isinstance(db, cantools.database.can.Database)
    assert {m.name for m in db.messages} == set(FRAMES)
    for message in db.messages:
        frame_id, dlc, signals = FRAMES[message.name]
        assert (message.frame_id, message.length) == (frame_id, dlc)
        assert not message.is_extended_frame
        assert {s.name for s in message.signals} == set(signals)
        for s in message.signals:
            got = (s.start, s.length, s.scale, s.minimum, s.maximum)
            assert got == signals[s.name], s.name
            assert s.byte_order == "little_endian"
            assert not s.is_signed
            assert s.offset == 0
