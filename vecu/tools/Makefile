# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
#
# check: ruff (with the S and B rule sets), mypy --strict and pytest.
# PYTHON is a Python >= 3.11 with ruff, mypy, pytest and cantools.

PYTHON ?= python3
export PYTHONDONTWRITEBYTECODE := 1

.PHONY: check clean

check:
	@fail=0; \
	$(PYTHON) -m ruff check vecu-step tests || fail=1; \
	$(PYTHON) -m mypy --strict vecu-step || fail=1; \
	$(PYTHON) -m mypy --strict tests || fail=1; \
	$(PYTHON) -m pytest || fail=1; \
	if [ $$fail -eq 0 ]; then echo 'check: PASS'; else echo 'check: FAIL'; exit 1; fi

clean:
	rm -rf build
