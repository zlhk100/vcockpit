# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Lei Zhou
#
# Build for Zephyr v4.5.0, board qemu_x86. Needs west on PATH, and ZEPHYR_BASE
# and ZEPHYR_SDK_INSTALL_DIR in the environment.
#
# Targets:
#   build      the program, build/app/zephyr/zephyr.elf (warnings are errors)
#   host-test  the scenario and frame test with the host compiler
#   check      the coding-standard gate (docs/coding-standard.md, "Build and analysis")
#   run        start the vECU on $(CAN_IF); stop it with Ctrl-C
#   clean
# Variables for run:
#   QEMU_BIN    the QEMU program
#   CAN_IF      host CAN interface, must be up
#   SERIAL_LOG  file that receives the vECU's console

QEMU_BIN   ?= qemu-system-x86_64
CAN_IF     ?= vcan0
SERIAL_LOG ?= build/qemu-vecu.log
NM         ?= nm

WARNINGS := -Wall -Wextra -Werror -Wconversion -Wsign-conversion -Wshadow \
	    -Wcast-qual -Wdouble-promotion -Wstrict-prototypes -Wmissing-prototypes \
	    -Wformat=2 -Wundef

SRCS := src/main.c src/scenario.c src/frames.c
HDRS := src/scenario.h src/frames.h
APP  := build/app
OBJ  := build/obj
ELF  := $(APP)/zephyr/zephyr.elf
OBJS := $(patsubst src/%.c,$(OBJ)/%.o,$(SRCS))

HOST_CC   ?= cc
HOST_TEST := build/host/chassis_vecu_test
SEND_TEST := build/host/send_test

CHECK_STATIC_STORAGE := ../../qnx/cluster-gauge/check-static-storage.sh
CPPCHECK_FLAGS := --enable=warning,style,performance,portability --std=c11 \
		  --error-exitcode=1 --inline-suppr '-DCAN_MSGQ_DEFINE(n,m)=struct k_msgq n'
CLANG_TIDY_CHECKS := -*,cert-*,bugprone-*
# Zephyr's include directories, taken from its own build, as system headers
ZEPHYR_INC = $$(tr ' ' '\n' < build/main.cmd | \
	     awk '/^-(isystem|imacros)$$/ { o = $$0; getline; print o, $$0; next } \
		  /^-I/ { print "-isystem", substr($$0, 3); next } /^-D/ { print }')

.PHONY: build host-test check run clean FORCE

build:
	west build -p auto -b qemu_x86 -d $(APP) .
	mkdir -p $(OBJ)
	for s in $(SRCS); do \
		cp $(APP)/CMakeFiles/app.dir/$$s.obj $(OBJ)/$$(basename $$s .c).o || exit 1; \
	done

host-test: $(HOST_TEST) $(SEND_TEST)
	./$(HOST_TEST)
	./$(SEND_TEST)

$(HOST_TEST): test/host_test.c src/scenario.c src/frames.c $(HDRS)
	mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O2 $(WARNINGS) -o $@ $(filter %.c,$^)

# main.c itself, compiled against the stand-ins for Zephyr in test/stub
$(SEND_TEST): test/send_test.c src/main.c src/scenario.c src/frames.c $(HDRS) test/stub/zephyr_stub.h
	mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O2 $(WARNINGS) -Itest/stub -Isrc -o $@ test/send_test.c src/scenario.c src/frames.c

# The gate. Every part runs, so one run shows every finding; any failing
# part, and any analyser that is not installed, fails the gate.
check:
	@fail=0; notrun=''; \
	echo '== check 1/4: Zephyr build, warnings as errors'; \
	if $(MAKE) --no-print-directory build; then echo 'check 1/4: PASS'; \
	else echo 'check 1/4: FAIL'; fail=1; fi; \
	echo '== check 2/4: host test'; \
	if $(MAKE) --no-print-directory host-test; then echo 'check 2/4: PASS'; \
	else echo 'check 2/4: FAIL'; fail=1; fi; \
	echo '== check 3/4: static storage (CS-STATE-1), forbidden calls and types'; \
	part=0; \
	$(CHECK_STATIC_STORAGE) '$(NM)' static-storage-allowlist.txt $(SRCS) || part=1; \
	if grep -nE '\b(sigaction|signal[[:space:]]*\(|K_THREAD_DEFINE|k_thread_create|volatile|float|double)\b' \
		$(SRCS) $(HDRS); then echo 'forbidden name used (above)'; part=1; \
	else echo 'no signal handler, thread, volatile or floating point in the source'; fi; \
	for o in $(OBJS); do \
		[ -f "$$o" ] || { echo "CS-RT-3: $$o missing, not checked"; part=1; continue; }; \
		u=$$($(NM) -u "$$o" | awk '{print $$NF}' | \
			grep -E '(^|_)(malloc|calloc|realloc|free|aligned_alloc|heap_alloc)$$'); \
		[ -z "$$u" ] || { echo "CS-RT-3: $$o imports $$u"; part=1; }; \
	done; \
	if grep -qx 'CONFIG_HEAP_MEM_POOL_SIZE=0' $(APP)/zephyr/.config; then \
		echo 'CS-RT-3: no heap: CONFIG_HEAP_MEM_POOL_SIZE=0'; \
	else echo 'CS-RT-3: heap configured'; part=1; fi; \
	if [ $$part -eq 0 ]; then echo 'check 3/4: PASS'; else echo 'check 3/4: FAIL'; fail=1; fi; \
	echo '== check 4/4: static analysis'; \
	part=0; \
	if command -v cppcheck >/dev/null 2>&1; then \
		cppcheck --version; \
		cppcheck $(CPPCHECK_FLAGS) $(SRCS) || part=1; \
	else echo 'cppcheck: NOT INSTALLED - not run, not a pass'; notrun="$$notrun cppcheck"; part=1; fi; \
	if command -v clang-tidy >/dev/null 2>&1; then \
		clang-tidy --version | head -1; \
		ninja -C $(APP) -t commands CMakeFiles/app.dir/src/main.c.obj | \
			grep -- '-c .*/src/main\.c' > build/main.cmd || part=1; \
		clang-tidy --quiet -checks='$(CLANG_TIDY_CHECKS)' --warnings-as-errors='*' \
			$(SRCS) -- -std=c11 --target=i386-unknown-elf $(ZEPHYR_INC) || part=1; \
	else echo 'clang-tidy: NOT INSTALLED - not run, not a pass'; notrun="$$notrun clang-tidy"; part=1; fi; \
	if [ $$part -eq 0 ]; then echo 'check 4/4: PASS'; else echo 'check 4/4: FAIL'; fail=1; fi; \
	[ -z "$$notrun" ] || echo "check: not run:$$notrun"; \
	if [ $$fail -eq 0 ]; then echo 'check: PASS'; else echo 'check: FAIL'; exit 1; fi

run:
	exec $(QEMU_BIN) -name qemu-vecu -m 32 -cpu qemu32,+nx,+pae -machine q35,acpi=off \
		-device isa-debug-exit,iobase=0xf4,iosize=0x04 \
		-display none -nic none -monitor none -serial file:$(SERIAL_LOG) \
		-object can-bus,id=canbus0 \
		-object can-host-socketcan,id=canhost0,if=$(CAN_IF),canbus=canbus0 \
		-device kvaser_pci,canbus=canbus0 -kernel $(ELF)

clean:
	rm -rf build
