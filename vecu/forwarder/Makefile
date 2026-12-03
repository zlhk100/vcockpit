# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
#
# check: ruff (rule sets E, F, W, S and B), mypy --strict and pytest.
# PYTHON is a Python >= 3.11 with kuksa-client 0.6.0, ruff, mypy, pytest and
# cantools. The forwarder itself needs only kuksa-client.

PYTHON ?= python3
export PYTHONDONTWRITEBYTECODE := 1

.PHONY: check clean

check:
	@fail=0; \
	$(PYTHON) -m ruff check vss_forwarder.py tests || fail=1; \
	$(PYTHON) -m mypy --strict vss_forwarder.py tests || fail=1; \
	$(PYTHON) -m pytest || fail=1; \
	if [ $$fail -eq 0 ]; then echo 'check: PASS'; else echo 'check: FAIL'; exit 1; fi

clean:
	rm -rf build
