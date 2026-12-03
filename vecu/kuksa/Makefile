# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
#
# vss:   copy the VSS 6.0 file out of the Databroker image into build/
# check: ruff (with the S and B rule sets), mypy --strict, pytest, and the
#        mapping check against that VSS file. Run "make vss" first.
# PYTHON is a Python >= 3.11 with ruff, mypy, pytest and cantools.

PYTHON ?= python3
DOCKER ?= docker
export PYTHONDONTWRITEBYTECODE := 1

IMAGE := ghcr.io/eclipse-kuksa/kuksa-databroker:0.7.1@sha256:529d8c6d3cc223362667672978bcb8f92c4d356b25aedd336e7a2e004d7279bd
VSS   := build/vss_release_6.0.json
DBC   := ../can/vcockpit-chassis.dbc
SRCS  := check_mapping.py tests

RUFF_FLAGS := --isolated --target-version py311 --line-length 100 \
	      --select E,F,W,S,B --cache-dir build/ruff
MYPY_FLAGS := --strict --python-version 3.11 --cache-dir build/mypy

.PHONY: vss check clean

vss:
	mkdir -p build
	id=$$($(DOCKER) create --pull never $(IMAGE)) && \
	{ $(DOCKER) cp $$id:/vss_release_6.0.json $(VSS); rc=$$?; \
	  $(DOCKER) rm $$id >/dev/null; exit $$rc; }

check:
	@fail=0; \
	$(PYTHON) -m ruff check $(RUFF_FLAGS) --per-file-ignores 'tests/*:S101' $(SRCS) || fail=1; \
	$(PYTHON) -m mypy $(MYPY_FLAGS) $(SRCS) || fail=1; \
	$(PYTHON) -m pytest -p no:cacheprovider tests || fail=1; \
	if [ -f $(VSS) ]; then \
		$(PYTHON) check_mapping.py --dbc $(DBC) --mapping vss_dbc.json --vss $(VSS) || fail=1; \
	else echo '$(VSS): missing, mapping not checked (run "make vss")'; fail=1; fi; \
	if [ $$fail -eq 0 ]; then echo 'check: PASS'; else echo 'check: FAIL'; exit 1; fi

clean:
	rm -rf build
