# Builds the official rv32ui and rv32um tests (riscv-tests) for the curl
# machine and runs them on the reference emulator:  make -C tests run
ROOT  := $(abspath ..)
ISA   := $(ROOT)/third_party/riscv-tests/isa
OUT   := $(ROOT)/build/tests
# fence_i needs Zifencei (self-modifying code) and ma_data tests misaligned
# access; neither is part of the machine (RV32I, aligned accesses only).
TESTS := $(filter-out fence_i ma_data,$(basename $(notdir $(wildcard $(ISA)/rv32ui/*.S))))
MTESTS := $(basename $(notdir $(wildcard $(ISA)/rv32um/*.S)))
ELFS  := $(addprefix $(OUT)/rv32ui-,$(addsuffix .elf,$(TESTS))) \
         $(addprefix $(OUT)/rv32um-,$(addsuffix .elf,$(MTESTS)))
ARCH  := --target=riscv32-unknown-elf -march=rv32im -mabi=ilp32

BUNDLE ?= $(ROOT)/build/gen/microcode.bundle
.PHONY: all run run-sim list
all: $(ELFS)

list:
	@echo $(ELFS)

# small C demo program (same memory map and crt0 as DOOM)
LIBGCC := $(shell riscv64-unknown-elf-gcc -march=rv32im -mabi=ilp32 -print-libgcc-file-name)
$(OUT)/demo.elf: $(ROOT)/tests/demo/demo.c $(ROOT)/guest/crt0.S $(ROOT)/guest/curlm.h
	@mkdir -p $(OUT)
	clang $(ARCH) -O2 -ffreestanding -nostdlib -fuse-ld=lld -I$(ROOT)/guest \
	  -Wl,-T,$(ROOT)/guest/link.ld -Wl,--no-relax -Wl,--defsym=HEAP_SIZE=0 -Wl,--defsym=STACK_SIZE=4096 \
	  $(ROOT)/guest/crt0.S $< $(LIBGCC) -o $@
demo: $(OUT)/demo.elf $(OUT)/mtest.elf

# every M instruction on many operands (run with curlsim --lockstep)
$(OUT)/mtest.elf: $(ROOT)/tests/mtest/mtest.c $(ROOT)/guest/crt0.S $(ROOT)/guest/curlm.h
	@mkdir -p $(OUT)
	clang $(ARCH) -O2 -ffreestanding -nostdlib -fuse-ld=lld -I$(ROOT)/guest \
	  -Wl,-T,$(ROOT)/guest/link.ld -Wl,--no-relax -Wl,--defsym=HEAP_SIZE=0 -Wl,--defsym=STACK_SIZE=4096 \
	  $(ROOT)/guest/crt0.S $< -o $@

$(OUT)/rv32ui-%.elf: $(ISA)/rv32ui/%.S $(ROOT)/tests/env/riscv_test.h
	@mkdir -p $(OUT)
	clang $(ARCH) -nostdlib -fuse-ld=lld -I$(ROOT)/tests/env -I$(ISA)/macros/scalar \
	  -Wl,-T,$(ROOT)/guest/link.ld -Wl,--no-relax -Wl,--defsym=HEAP_SIZE=0 -Wl,--defsym=STACK_SIZE=4096 \
	  $< -o $@

$(OUT)/rv32um-%.elf: $(ISA)/rv32um/%.S $(ROOT)/tests/env/riscv_test.h
	@mkdir -p $(OUT)
	clang $(ARCH) -nostdlib -fuse-ld=lld -I$(ROOT)/tests/env -I$(ISA)/macros/scalar \
	  -Wl,-T,$(ROOT)/guest/link.ld -Wl,--no-relax -Wl,--defsym=HEAP_SIZE=0 -Wl,--defsym=STACK_SIZE=4096 \
	  $< -o $@

run: all
	@pass=0; fail=0; for t in $(ELFS); do \
	  if $(ROOT)/build/emu/refemu --test $$t 2>/dev/null; then pass=$$((pass+1)); \
	  else fail=$$((fail+1)); echo "FAIL $$t"; fi; done; \
	  echo "rv32ui+rv32um on refemu: $$pass passed, $$fail failed"; [ $$fail -eq 0 ]

run-sim: all
	@pass=0; fail=0; for t in $(ELFS); do \
	  if $(ROOT)/build/sim/curlsim --bundle $(BUNDLE) --elf $$t --lockstep --test --quiet 2>/dev/null; \
	  then pass=$$((pass+1)); else fail=$$((fail+1)); echo "FAIL $$t"; fi; done; \
	  echo "rv32ui+rv32um on curlsim (lockstep with refemu): $$pass passed, $$fail failed"; [ $$fail -eq 0 ]
