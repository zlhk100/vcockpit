#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
"""Check the CAN to VSS mapping against the CAN definition and the VSS file.

  check_mapping.py --dbc FILE --mapping FILE --vss FILE

Rules:
  vss-leaf        every mapped signal exists in the VSS file
  vss-type        with the same type
  vss-datatype    and the same datatype
  dbc-signal      every dbc2vss signal exists in the CAN definition
  required-leaf   the five signals of the vECU are all mapped
  no-vss2dbc      nothing is mapped back from VSS to CAN

Each failed rule is printed with its name. Exit status: 0 all rules hold,
1 a rule failed, 2 usage or file error.
"""

import argparse
import json
import sys
from pathlib import Path
from typing import Any

import cantools

REQUIRED_LEAVES = (
    "Vehicle.Speed",
    "Vehicle.Body.Lights.DirectionIndicator.Left.IsSignaling",
    "Vehicle.Body.Lights.DirectionIndicator.Right.IsSignaling",
    "Vehicle.Chassis.ParkingBrake.IsEngaged",
    "Vehicle.Chassis.Axle.Row1.Wheel.Left.Brake.IsFluidLevelLow",
)

Node = dict[str, Any]


def leaves(tree: Node, prefix: str = "") -> dict[str, Node]:
    """Return every node that is not a branch, by its dotted name."""
    found: dict[str, Node] = {}
    for name, node in tree.items():
        path = prefix + name
        if not isinstance(node, dict):
            raise ValueError(f"{path}: not a JSON object")
        if node.get("type") == "branch":
            children = node.get("children", {})
            if not isinstance(children, dict):
                raise ValueError(f"{path}: children is not a JSON object")
            found.update(leaves(children, path + "."))
        else:
            found[path] = node
    return found


def has_key(node: object, key: str) -> bool:
    """Say whether key occurs anywhere in the tree."""
    if isinstance(node, dict):
        return key in node or any(has_key(value, key) for value in node.values())
    if isinstance(node, list):
        return any(has_key(value, key) for value in node)
    return False


def check(dbc_signals: set[str], mapping: Node, vss: Node) -> list[str]:
    """Return one line per failed rule; an empty list means all hold."""
    errors: list[str] = []
    mapped = leaves(mapping)
    defined = leaves(vss)
    for path, node in mapped.items():
        entry = defined.get(path)
        if entry is None:
            errors.append(f"vss-leaf: {path} is not in the VSS file")
        else:
            for key in ("type", "datatype"):
                if key not in node or node[key] != entry.get(key):
                    errors.append(
                        f"vss-{key}: {path} has {node.get(key)!r}, VSS has {entry.get(key)!r}"
                    )
        dbc2vss = node.get("dbc2vss")
        signal = dbc2vss.get("signal") if isinstance(dbc2vss, dict) else None
        if not isinstance(signal, str) or signal not in dbc_signals:
            errors.append(f"dbc-signal: {path} uses {signal!r}, which is not in the CAN definition")
    for path in REQUIRED_LEAVES:
        if path not in mapped:
            errors.append(f"required-leaf: {path} is not mapped")
    if has_key(mapping, "vss2dbc"):
        errors.append("no-vss2dbc: the mapping contains vss2dbc")
    return errors


def load_json(path: Path) -> Node:
    """Read a file that holds one JSON object."""
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"{path}: not a JSON object")
    return data


def load_dbc_signals(path: Path) -> set[str]:
    """Read the names of all signals in a CAN definition."""
    database = cantools.database.load_file(str(path))
    if not isinstance(database, cantools.database.can.Database):
        raise ValueError(f"{path}: not a CAN definition")
    return {signal.name for message in database.messages for signal in message.signals}


def main(argv: list[str]) -> int:
    """Run the check; see the module text for the exit status."""
    parser = argparse.ArgumentParser(description="Check the CAN to VSS mapping.")
    for option in ("--dbc", "--mapping", "--vss"):
        parser.add_argument(option, type=Path, required=True, metavar="FILE")
    args = parser.parse_args(argv)
    try:
        errors = check(load_dbc_signals(args.dbc), load_json(args.mapping), load_json(args.vss))
    except (OSError, ValueError, cantools.Error) as error:
        print(f"check_mapping: {error}", file=sys.stderr)
        return 2
    for line in errors:
        print(line, file=sys.stderr)
    print(f"check_mapping: {'FAIL' if errors else 'PASS'}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
