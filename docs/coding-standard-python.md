<!--
SPDX-License-Identifier: CC-BY-4.0
Copyright (C) 2026 Lei Zhou
-->

# Python coding rules (host tools)

Python code vcockpit owns runs on the host only: the virtual ECU's step tool, the VSS mapping check and the
forwarder. Each directory's `make check` enforces these rules.

- Python 3.11 or later. The standard library first; a third-party package only where it is the owner's own client
  or format library, pinned to an exact version in `pyproject.toml`.
- `ruff check` with the rule sets `E`, `F` and `W` (errors and style), `S` (security) and `B` (likely bugs). A
  suppressed finding carries a reason on the same line.
- `mypy --strict` reports nothing.
- `pytest` covers every pure function: encoding, decoding, validation and parsing.
- No mutable state at module level. Module-level names are constants; state lives in objects that `main` or the
  event loop owns.
- Input from the network, files or the command line is validated completely before use. Malformed input is dropped
  and counted; it never ends the program.
- Sockets bind to 127.0.0.1 unless the design says otherwise.

C code follows the [C coding standard](coding-standard.md).
