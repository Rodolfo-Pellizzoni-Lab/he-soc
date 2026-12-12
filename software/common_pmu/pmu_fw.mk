# Shared build for the Ibex PMU firmware (RV32IM), included by <test>/pmu_firmware/Makefile.
# The including directory provides *.c. crt0.s and linker.ld there override the ones in common_pmu/.
#
# PMU_CC=clang compiles with the XApmu clang (builtins); linking stays with GNU ld.
# PMU_CFLAGS_EXTRA is appended to CFLAGS (e.g. -DPMU_NO_BUILTINS, -Os).
# CLANG: llvm-project (branch xapmu-llvm23) next to he-soc, built in llvm-project/build.

PMU_FW_MK_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))

RISCV_PREFIX ?= riscv64-unknown-elf-
GCC     = $(RISCV_PREFIX)gcc
OBJDUMP = $(RISCV_PREFIX)objdump
OBJCOPY = $(RISCV_PREFIX)objcopy

PMU_CC ?= gcc
PMU_CFLAGS_EXTRA ?=
CLANG  ?= $(abspath $(PMU_FW_MK_DIR)../../../llvm-project/build/bin/clang)

SW_HOME ?= $(abspath $(PMU_FW_MK_DIR)..)

# GCC 8.3.0 (SiFive) bundles CSR instructions into rv32im; GCC 12 and later need _zicsr for crt0
ZICSR := $(shell echo 'csrr a0, mcycle' | $(GCC) -march=rv32im_zicsr -mabi=ilp32 -x assembler -c -o /dev/null - \
                   2>/dev/null && echo _zicsr)
GCC_ARCH = -march=rv32im$(ZICSR) -mabi=ilp32 -mcmodel=medlow
ifeq ($(PMU_CC),clang)
CC   = $(CLANG)
ARCH = --target=riscv32-unknown-elf -march=rv32im_zicsr_xapmu -mabi=ilp32 -mcmodel=medlow \
       -Wno-unused-command-line-argument
else
CC   = $(GCC)
ARCH = $(GCC_ARCH)
endif

# pmu_defines.h and pmu_hw_desc.h: inc/pmu. FW_DEFS carries -DSOC_NUM_CORES from ../Makefile
FW_CFLAGS = -Wall -fvisibility=hidden -ffreestanding -O2 -nostdlib \
            -I $(SW_HOME)/inc/pmu $(FW_DEFS) $(PMU_CFLAGS_EXTRA)
CFLAGS = $(ARCH) $(FW_CFLAGS)

CRT0     = $(firstword $(wildcard crt0.s) $(PMU_FW_MK_DIR)crt0.s)
LDSCRIPT = $(firstword $(wildcard linker.ld) $(PMU_FW_MK_DIR)linker.ld)
LDFLAGS  = -T $(LDSCRIPT) -nostdlib

BUILD_DIR = build

TARGET   = $(BUILD_DIR)/pmu_firmware.elf
ASM_FILE = $(BUILD_DIR)/pmu_firmware.asm
BIN_FILE = $(BUILD_DIR)/pmu_firmware.bin

OBJ_FILES = $(BUILD_DIR)/crt0.o $(patsubst %.c,$(BUILD_DIR)/%.o,$(wildcard *.c))

.PHONY: all clean dump generate-bin-files

all: $(TARGET) dump

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/crt0.o: $(CRT0) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.c $(SW_HOME)/inc/pmu/pmu_hw_desc.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJ_FILES) $(LDSCRIPT) | $(BUILD_DIR)
	$(GCC) $(GCC_ARCH) $(FW_CFLAGS) $(LDFLAGS) $(OBJ_FILES) -o $@

dump: $(TARGET)
	$(OBJDUMP) -D $(TARGET) > $(ASM_FILE)
	$(OBJCOPY) -O binary $(TARGET) $(BIN_FILE)

# Separate binaries for .text (ISPM) and .data/.rodata/.bss (DSPM + 0x200): CVA6 loads them
generate-bin-files: $(TARGET)
	$(OBJCOPY) -O binary --only-section=.text $(TARGET) $(BUILD_DIR)/text_section.bin
	$(OBJCOPY) -O binary --only-section=.data --only-section=.rodata --only-section=.bss \
	    $(TARGET) $(BUILD_DIR)/data_rodata_bss.bin
	@echo ""
	@echo "=== PMU Firmware Binary Sizes ==="
	@ls -lh $(BUILD_DIR)/text_section.bin $(BUILD_DIR)/data_rodata_bss.bin
	@echo ""

clean:
	rm -rf $(BUILD_DIR)
