# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
"""One passing case, and one failing case for each rule of the check."""

import copy
import json
import subprocess
import sys
from pathlib import Path
from typing import Any

import pytest

KUKSA = Path(__file__).parents[1]
TOOL = KUKSA / "check_mapping.py"
DBC = KUKSA.parent / "can" / "vcockpit-chassis.dbc"
MAPPING = json.loads((KUKSA / "vss_dbc.json").read_text(encoding="utf-8"))

SPEED = ("Vehicle", "Speed")
LEFT = ("Vehicle", "Body", "Lights", "DirectionIndicator", "Left", "IsSignaling")
FLUID = ("Vehicle", "Chassis", "Axle", "Row1", "Wheel", "Left", "Brake", "IsFluidLevelLow")


def vss_tree() -> dict[str, Any]:
    """The part of a VSS file that the mapping needs, written out by hand."""

    def leaf(kind: str, datatype: str) -> dict[str, Any]:
        return {"type": kind, "datatype": datatype}

    def branch(**children: Any) -> dict[str, Any]:
        return {"type": "branch", "children": children}

    lamp = branch(IsSignaling=leaf("actuator", "boolean"))
    return {
        "Vehicle": branch(
            Speed=leaf("sensor", "float"),
            Body=branch(Lights=branch(DirectionIndicator=branch(Left=lamp, Right=lamp))),
            Chassis=branch(
                ParkingBrake=branch(IsEngaged=leaf("actuator", "boolean")),
                Axle=branch(
                    Row1=branch(
                        Wheel=branch(
                            Left=branch(
                                Brake=branch(IsFluidLevelLow=leaf("sensor", "boolean"))
                            )
                        )
                    )
                ),
            ),
        )
    }


def siblings(tree: dict[str, Any], path: tuple[str, ...]) -> dict[str, Any]:
    """The children of the branch that holds the node at path."""
    children = tree
    for name in path[:-1]:
        children = children[name]["children"]
    return children


def run(tmp_path: Path, mapping: object, vss: object, dbc: Path = DBC) -> tuple[int, str]:
    """Run the check as a program on the two trees."""
    mapping_file = tmp_path / "mapping.json"
    vss_file = tmp_path / "vss.json"
    mapping_file.write_text(json.dumps(mapping), encoding="utf-8")
    vss_file.write_text(json.dumps(vss), encoding="utf-8")
    result = subprocess.run(  # noqa: S603 - fixed program, our own arguments
        [sys.executable, str(TOOL), "--dbc", str(dbc), "--mapping", str(mapping_file),
         "--vss", str(vss_file)],
        capture_output=True, text=True, check=False,
    )
    return result.returncode, result.stdout + result.stderr


def failed_rules(output: str) -> set[str]:
    """The names of the rules that the output says failed."""
    lines = [line for line in output.splitlines() if not line.startswith("check_mapping:")]
    return {line.split(":", 1)[0] for line in lines}


def test_mapping_passes(tmp_path: Path) -> None:
    status, output = run(tmp_path, MAPPING, vss_tree())
    assert (status, output) == (0, "check_mapping: PASS\n")


def test_leaf_missing_from_vss(tmp_path: Path) -> None:
    vss = copy.deepcopy(vss_tree())
    del siblings(vss, SPEED)["Speed"]
    status, output = run(tmp_path, MAPPING, vss)
    assert status == 1 and failed_rules(output) == {"vss-leaf"}


@pytest.mark.parametrize(
    ("key", "value"), [("type", "sensor"), ("datatype", "uint8")]
)
def test_type_or_datatype_differs(tmp_path: Path, key: str, value: str) -> None:
    mapping = copy.deepcopy(MAPPING)
    siblings(mapping, LEFT)["IsSignaling"][key] = value
    status, output = run(tmp_path, mapping, vss_tree())
    assert status == 1 and failed_rules(output) == {f"vss-{key}"}


def test_signal_missing_from_dbc(tmp_path: Path) -> None:
    mapping = copy.deepcopy(MAPPING)
    siblings(mapping, SPEED)["Speed"]["dbc2vss"]["signal"] = "NoSuchSignal"
    status, output = run(tmp_path, mapping, vss_tree())
    assert status == 1 and failed_rules(output) == {"dbc-signal"}


def test_required_leaf_missing(tmp_path: Path) -> None:
    mapping = copy.deepcopy(MAPPING)
    del siblings(mapping, FLUID)["IsFluidLevelLow"]
    status, output = run(tmp_path, mapping, vss_tree())
    assert status == 1 and failed_rules(output) == {"required-leaf"}


def test_vss2dbc_present(tmp_path: Path) -> None:
    mapping = copy.deepcopy(MAPPING)
    siblings(mapping, LEFT)["IsSignaling"]["vss2dbc"] = {"signal": "TurnLampLeft"}
    status, output = run(tmp_path, mapping, vss_tree())
    assert status == 1 and failed_rules(output) == {"no-vss2dbc"}


def test_unreadable_input(tmp_path: Path) -> None:
    status, _ = run(tmp_path, MAPPING, [], DBC)
    assert status == 2
    status, _ = run(tmp_path, MAPPING, vss_tree(), tmp_path / "missing.dbc")
    assert status == 2
