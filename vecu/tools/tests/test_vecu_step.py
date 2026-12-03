# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
"""Tests of the host step tool; no CAN interface is needed."""

import socket
import struct
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
from pathlib import Path
from types import ModuleType
from typing import Any

import cantools
import pytest

TOOL = Path(__file__).parents[1] / "vecu-step"
DBC = Path(__file__).parents[2] / "can" / "vcockpit-chassis.dbc"


def load_tool() -> ModuleType:
    """Import the tool, whose file name has no .py ending."""
    spec = spec_from_loader("vecu_step", SourceFileLoader("vecu_step", str(TOOL)))
    assert spec is not None and spec.loader is not None
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


tool = load_tool()


@pytest.mark.parametrize(
    ("signal", "text", "value"),
    [
        ("speed", "0", 0),
        ("speed", "0.01", 1),
        ("speed", "12.5", 1250),
        ("speed", "99.99", 9999),
        ("speed", "250.00", 25000),
        ("turn_left", "1", 1),
        ("turn_right", "0", 0),
        ("parking_brake", "1", 1),
        ("fluid_low", "0", 0),
    ],
)
def test_value(signal: str, text: str, value: int) -> None:
    assert tool.parse_value(signal, text) == value


@pytest.mark.parametrize(
    ("signal", "text"),
    [
        ("speed", "250.01"),
        ("speed", "-1"),
        ("speed", "1.234"),
        ("speed", "nan"),
        ("speed", "inf"),
        ("speed", ""),
        ("speed", "1e2"),
        ("turn_left", "2"),
        ("turn_left", "on"),
        ("fluid_low", ""),
    ],
)
def test_bad_value(signal: str, text: str) -> None:
    with pytest.raises(tool.InputError):
        tool.parse_value(signal, text)


def test_frames_decode_with_the_can_definition() -> None:
    db: Any = cantools.database.load_file(DBC)
    cases = [("speed", "123.45", 1, 12345), ("turn_left", "1", 2, 1), ("turn_right", "0", 3, 0)]
    cases += [("parking_brake", "1", 4, 1), ("fluid_low", "0", 5, 0)]
    for signal, text, number, value in cases:
        data = tool.encode(tool.parse_set(0.0, signal, text), 200)
        got = db.decode_message("VECU_Step", data, decode_choices=False)
        assert got == {"StepCmd": 1, "StepSignal": number, "StepValue": value, "StepSeq": 200}
        assert data == db.encode_message("VECU_Step", got)
    steps, _ = tool.parse_args(["resume"])
    assert tool.encode(steps[0], 1) == bytes([2, 0, 0, 0, 1, 0, 0, 0])


def test_arguments() -> None:
    steps, interface = tool.parse_args(["set", "speed", "50.00"])
    assert (len(steps), steps[0].value, interface) == (1, 5000, "vcan0")
    _, interface = tool.parse_args(["--interface", "vcan7", "resume"])
    assert interface == "vcan7"


@pytest.mark.parametrize(
    "argv",
    [[], ["set"], ["set", "speed"], ["set", "horn", "1"], ["set", "speed", "x"], ["stop"]],
)
def test_usage_error(argv: list[str]) -> None:
    with pytest.raises(SystemExit) as caught:
        tool.parse_args(argv)
    assert caught.value.code == 2


def test_command_and_scenario_together(tmp_path: Path) -> None:
    with pytest.raises(SystemExit) as caught:
        tool.parse_args(["--scenario", str(tmp_path / "s"), "resume"])
    assert caught.value.code == 2


def test_scenario() -> None:
    steps = tool.parse_scenario("0 speed 10.00\n1.5 turn_left 1\n")
    assert [(s.delay_s, s.signal, s.value) for s in steps] == [(0.0, 1, 1000), (1.5, 2, 1)]


@pytest.mark.parametrize(
    ("text", "line"),
    [
        ("0 speed\n", 1),
        ("0 speed 1\n0 horn 1\n", 2),
        ("# note\n\n  # more\n0 speed\n", 4),
        ("0 speed 1\n0 speed 1\n-1 speed 1\n", 3),
        ("nan speed 1\n", 1),
        ("99999 speed 1\n", 1),
        ("0 turn_left 7\n", 1),
    ],
)
def test_bad_scenario_names_the_line(
    text: str, line: int, tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    path = tmp_path / "scenario"
    path.write_text(text, encoding="utf-8")
    with pytest.raises(SystemExit) as caught:
        tool.parse_args(["--scenario", str(path)])
    assert caught.value.code == 2
    assert f"line {line}:" in capsys.readouterr().err


def test_scenario_ignores_blank_and_comment_lines() -> None:
    steps = tool.parse_scenario("# start\n\n0 speed 1\n   \n\t# mid 1 2\n2 turn_left 1\n\n")
    assert [(s.delay_s, s.signal, s.value) for s in steps] == [(0.0, 1, 100), (2.0, 2, 1)]


@pytest.mark.parametrize("text", ["", "\n", "# only a comment\n"])
def test_scenario_without_steps(text: str) -> None:
    with pytest.raises(tool.InputError):
        tool.parse_scenario(text)


def test_missing_scenario_file(tmp_path: Path) -> None:
    with pytest.raises(SystemExit) as caught:
        tool.parse_args(["--scenario", str(tmp_path / "none")])
    assert caught.value.code == 2


def test_send_error() -> None:
    assert tool.main(["--interface", "no-such-if", "resume"]) == 1


class FakeSocket:
    """Stands in for the CAN socket and keeps what is sent."""

    sent: list[bytes]

    def __init__(self) -> None:
        self.sent = []

    def __enter__(self) -> "FakeSocket":
        return self

    def __exit__(self, *_: object) -> None:
        return None

    def bind(self, _: tuple[str]) -> None:
        return None

    def send(self, data: bytes) -> int:
        self.sent.append(data)
        return len(data)


def test_sequence_and_log(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    fake = FakeSocket()
    monkeypatch.setattr(socket, "socket", lambda *_: fake)
    steps = [tool.parse_set(0.0, "fluid_low", "1")] * 257
    tool.send_all(steps, "vcan0")
    frames = [struct.unpack("=IB3x8s", f) for f in fake.sent]
    assert {(f[0], f[1]) for f in frames} == {(0x300, 8)}
    assert [f[2][4] for f in frames] == [*range(1, 256), 0, 1]
    lines = capsys.readouterr().out.splitlines()
    assert len(lines) == 257
    assert lines[0].startswith("vecu-step: seq=1 set fluid_low=1 t_real_ns=")
