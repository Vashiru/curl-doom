# Builds build/guest/doom.elf: doomgeneric for RV32IM (multiply/divide in
# hardware, i.e. as lookups), freestanding, picolibc, libgcc.
#
#   make -C guest [ISA=rv32im|rv32i] [ZONE_KB=...] [HEAP_KB=...] [STACK_KB=...] [SCREENBLOCKS=10] [DETAIL=0]
#
# ISA=rv32i builds the earlier machine's guest (software multiply/divide in
# libgcc), for comparison; the machine runs either.
ROOT      := $(abspath ..)
ISA       ?= rv32im
DG        := $(ROOT)/third_party/doomgeneric/doomgeneric
OUT       := $(ROOT)/build/guest$(if $(filter rv32im,$(ISA)),,-$(ISA))
PICO      := /usr/lib/picolibc/riscv64-unknown-elf
LIBGCC    := $(shell riscv64-unknown-elf-gcc -march=$(ISA) -mabi=ilp32 -print-libgcc-file-name)

ZONE_KB      ?= 1024
HEAP_KB      ?= 384
STACK_KB     ?= 32
SCREENBLOCKS ?= 10
DETAIL       ?= 0

CC := clang
ARCH := --target=riscv32-unknown-elf -march=$(ISA) -mabi=ilp32
CFLAGS := $(ARCH) -O2 -g -ffreestanding -fno-strict-aliasing -fwrapv -fcommon \
  -fno-pic -mno-relax -fno-asynchronous-unwind-tables \
  -isystem $(PICO)/include -I$(OUT)/src -I$(ROOT)/guest \
  -DCMAP256 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 \
  -DCURLM_ZONE_BYTES=$$(($(ZONE_KB)*1024)) -DCURLM_SCREENBLOCKS=$(SCREENBLOCKS) -DCURLM_DETAIL=$(DETAIL) \
  -Wno-everything
LDFLAGS := $(ARCH) -nostdlib -fuse-ld=lld -Wl,-T,$(ROOT)/guest/link.ld -Wl,--no-relax \
  -Wl,--defsym=HEAP_SIZE=$$(($(HEAP_KB)*1024)) -Wl,--defsym=STACK_SIZE=$$(($(STACK_KB)*1024)) \
  -Wl,-Map,$(OUT)/doom.map

# doomgeneric's own object list, minus the files the platform layer replaces.
DG_SRC := dummy am_map doomdef doomstat dstrings d_event d_items d_iwad d_loop d_main d_mode d_net \
  f_finale f_wipe g_game hu_lib hu_stuff info i_cdmus i_endoom i_joystick i_scale i_sound i_system \
  i_timer memio m_argv m_bbox m_cheat m_config m_controls m_fixed m_menu m_misc m_random p_ceilng \
  p_doors p_enemy p_floor p_inter p_lights p_map p_maputl p_mobj p_plats p_pspr p_saveg p_setup \
  p_sight p_spec p_switch p_telept p_tick p_user r_bsp r_data r_draw r_main r_plane r_segs r_sky \
  r_things sha1 sounds statdump st_lib st_stuff s_sound tables v_video wi_stuff w_checksum w_file \
  w_main w_wad z_zone i_input doomgeneric
PL_SRC := platform curlm_video curlm_wad

OBJS := $(OUT)/crt0.o $(addprefix $(OUT)/obj/,$(addsuffix .o,$(DG_SRC) $(PL_SRC)))

.PHONY: all clean
.SECONDARY:
all: $(OUT)/doom.elf

$(OUT)/src/.patched: $(ROOT)/guest/doomgeneric.patch
	rm -rf $(OUT)/src && mkdir -p $(OUT)/src && cp $(DG)/*.c $(DG)/*.h $(OUT)/src/
	cd $(OUT)/src && patch -s -p1 < $(ROOT)/guest/doomgeneric.patch
	touch $@

$(OUT)/src/%.c: $(OUT)/src/.patched ;

$(OUT)/obj/%.o: $(OUT)/src/%.c $(OUT)/src/.patched $(ROOT)/guest/Makefile
	@mkdir -p $(OUT)/obj
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/obj/%.o: $(ROOT)/guest/%.c $(ROOT)/guest/curlm.h $(OUT)/src/.patched $(ROOT)/guest/Makefile
	@mkdir -p $(OUT)/obj
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/crt0.o: $(ROOT)/guest/crt0.S
	@mkdir -p $(OUT)
	$(CC) $(ARCH) -c $< -o $@

$(OUT)/doom.elf: $(OBJS) $(ROOT)/guest/link.ld
	$(CC) $(LDFLAGS) $(OBJS) $(PICO)/lib/$(ISA)/ilp32/libc.a $(LIBGCC) -o $@
	llvm-size $@

clean:
	rm -rf $(OUT)
