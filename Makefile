# curl machine: build everything.
#   make            guest, reference emulator, simulator, microcode bundle, tests
#   make check      rv32ui on refemu + curlsim (lockstep), DFA self-check
#   make deps       fetch third-party sources (doomgeneric, riscv-tests)
CC      ?= gcc
CFLAGS  ?= -O2 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter
B       := build

.PHONY: all guest emu sim gen tests check deps clean
all: guest emu sim gen tests

deps:
	./scripts/fetch-deps.sh

guest:
	$(MAKE) -C guest

emu: $(B)/emu/refemu
$(B)/emu/refemu: emu/refemu.c emu/rv32.h emu/machine.h guest/curlm.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ emu/refemu.c

sim: $(B)/sim/curlsim
$(B)/sim/curlsim: sim/curlsim.c sim/sha256.h emu/rv32.h emu/machine.h guest/curlm.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@.new sim/curlsim.c && mv $@.new $@

gen: $(B)/gen/microcode.bundle
$(B)/gen/microcode.bundle: gen/gen.py gen/memmap.py guest/curlm.h
	@mkdir -p $(dir $@)
	python3 -I gen/gen.py $@

tests:
	$(MAKE) -C tests all demo

check: all
	$(MAKE) -s -C tests run run-sim

clean:
	rm -rf $(B)
