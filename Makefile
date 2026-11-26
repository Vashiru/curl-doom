# curl machine: build everything.
#   make            guest, reference emulator, simulator, microcode bundle, tests
#   make curl       the machine's curl (static, file:// only; scripts/build-curl.sh)
#   make check      rv32ui + rv32um on refemu and curlsim (lockstep), M operand sweep
#   make deps       fetch third-party sources (doomgeneric, riscv-tests)
CC      ?= gcc
CFLAGS  ?= -O2 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter
B       := build

.PHONY: all guest emu sim gen tests check deps clean curl
all: guest emu sim gen tests

deps:
	./scripts/fetch-deps.sh

guest:
	$(MAKE) -C guest

curl: $(B)/curl/curl
$(B)/curl/curl: scripts/build-curl.sh
	./scripts/build-curl.sh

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
	$(B)/sim/curlsim --bundle $(B)/gen/microcode.bundle --elf $(B)/tests/mtest.elf --lockstep --quiet

clean:
	rm -rf $(B)
