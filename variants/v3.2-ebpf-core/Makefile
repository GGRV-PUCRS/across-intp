# V3.2 eBPF/CO-RE IntP Makefile (in-kernel aggregating variant)
#
# Differs from V3 only in:
#   - sources are intp_agg.{bpf.c,c,h,_args.c,_args.h}, programs.c and sample.c,
#     next to common/, of which v3, v3.3 and v2.1 have the same files
#   - binary is intp-ebpf-core
#   - no ring buffer; userspace polls per-CPU/hash maps each interval
#
# Build pipeline mirrors V3 exactly:
#   1. Dump running kernel's BTF into src/vmlinux.h        (bpftool btf dump)
#   2. Compile eBPF programs to portable bytecode          (clang -target bpf)
#   3. Generate libbpf skeleton header from BPF object     (bpftool gen skeleton)
#   4. Compile userspace sources                           (gcc/cc)
#   5. Link userspace binary against libbpf                (-lbpf -lelf -lz -lpthread -lm)
#
# Requirements:
#   - Linux kernel 5.8+ with CONFIG_DEBUG_INFO_BTF=y
#   - clang 11+
#   - libbpf 0.8+, libbpf-dev
#   - bpftool (linux-tools-$(uname -r) or linux-tools-generic)
#   - libelf-dev, zlib1g-dev
#
# Ubuntu 24.04:
#   sudo apt install clang libbpf-dev libelf-dev zlib1g-dev \
#                    linux-tools-common linux-tools-generic

CLANG       ?= clang
CC          ?= gcc

BPFTOOL     ?= $(shell \
  if bpftool version >/dev/null 2>&1; then \
    echo bpftool; \
  else \
    ls -1 /usr/lib/linux-tools/*/bpftool 2>/dev/null | sort -V | tail -1; \
  fi)

CFLAGS      ?= -g -O2 -Wall -Wextra -Wpedantic -Werror -Wno-overlength-strings -std=c11 -D_GNU_SOURCE
BPF_CFLAGS  ?= -g -O2 -Wall
LDFLAGS     ?=
LDLIBS      ?= -lbpf -lelf -lz -lpthread -lm

SRC_DIR     := src
COMMON_DIR  := common

BPF_SRC     := $(SRC_DIR)/intp_agg.bpf.c
BPF_OBJ     := $(SRC_DIR)/intp_agg.bpf.o
BPF_SKEL    := $(SRC_DIR)/intp_agg.skel.h
VMLINUX_H   := $(SRC_DIR)/vmlinux.h

USER_SRCS   := $(addprefix $(SRC_DIR)/,intp_agg.c intp_agg_args.c programs.c \
                 sample.c) \
               $(addprefix $(COMMON_DIR)/,count.c detect.c hardware.c notes.c \
                 perfev.c procutil.c resctrl.c stall.c target.c)
USER_OBJS   := $(USER_SRCS:.c=.o)
HEADERS     := $(filter-out $(BPF_SKEL) $(VMLINUX_H), \
                 $(wildcard $(SRC_DIR)/*.h $(COMMON_DIR)/*.h))

BINARY      := intp-ebpf-core

INCLUDES    := -I$(SRC_DIR) -I$(COMMON_DIR)

# The unit tests need neither root nor BPF.
UNIT_CC     := $(CC) -Wall -Wextra -Wpedantic -Werror -std=c11 -D_GNU_SOURCE $(INCLUDES)

UNAME_M     := $(shell uname -m)
ifeq ($(UNAME_M),x86_64)
  BPF_ARCH := x86
else ifeq ($(UNAME_M),aarch64)
  BPF_ARCH := arm64
else ifeq ($(UNAME_M),armv7l)
  BPF_ARCH := arm
else
  BPF_ARCH := $(UNAME_M)
endif
BPF_CFLAGS += -target bpf -D__TARGET_ARCH_$(BPF_ARCH) $(INCLUDES)

.PHONY: all clean deps vmlinux skeleton test test-full test-amplification test-unit

all: deps $(BINARY)

deps:
	@command -v $(CLANG) >/dev/null 2>&1 || { echo "ERROR: clang not installed (apt install clang)"; exit 1; }
	@command -v $(BPFTOOL) >/dev/null 2>&1 || { echo "ERROR: bpftool not installed (apt install linux-tools-generic)"; exit 1; }
	@test -f /sys/kernel/btf/vmlinux || { echo "ERROR: /sys/kernel/btf/vmlinux not found -- kernel needs CONFIG_DEBUG_INFO_BTF=y"; exit 1; }
	@pkg-config --exists libbpf 2>/dev/null || test -f /usr/include/bpf/libbpf.h || { echo "ERROR: libbpf not installed (apt install libbpf-dev)"; exit 1; }

# Step 1: vmlinux.h -- auto-generated from the running kernel's BTF.
$(VMLINUX_H):
	@echo "  BTF      $@"
	@$(BPFTOOL) btf dump file /sys/kernel/btf/vmlinux format c > $@

vmlinux: $(VMLINUX_H)

# Step 2: compile eBPF programs. Emit bytecode that CO-RE relocates at load.
$(BPF_OBJ): $(BPF_SRC) $(VMLINUX_H) $(SRC_DIR)/intp_agg.bpf.h
	@echo "  BPF CC   $@"
	@$(CLANG) $(BPF_CFLAGS) -c $< -o $@

# Step 3: libbpf skeleton header encapsulates load/attach/destroy lifecycle.
$(BPF_SKEL): $(BPF_OBJ)
	@echo "  SKEL     $@"
	@$(BPFTOOL) gen skeleton $< > $@

skeleton: $(BPF_SKEL)

# Step 4: compile userspace. Only programs.c includes the skeleton.
$(SRC_DIR)/programs.o: $(BPF_SKEL)

$(USER_OBJS): %.o: %.c $(HEADERS)
	@echo "  CC       $@"
	@$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

# Step 5: link. -lbpf pulls in libbpf; elf/z are its transitive dependencies.
$(BINARY): $(USER_OBJS)
	@echo "  LD       $@"
	@$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

# A resctrl tree for tests/integration/test-simulated.sh.
SIM         := tests/integration/simresctrl.so

$(SIM): tests/integration/simresctrl.c
	@$(CC) $(CFLAGS) -shared -fPIC -o $@ $< -ldl

# The target of tests/integration/test-process-tree.sh.
FORKS       := tests/integration/forks

$(FORKS): tests/integration/forks.c
	@$(CC) $(CFLAGS) -o $@ $< -lpthread

test: $(BINARY) $(SIM) $(FORKS)
	@bash tests/integration/test-load-attach.sh
	@BIN=./$(BINARY) bash tests/integration/test-simulated.sh
	@BIN=./$(BINARY) bash tests/integration/test-process-tree.sh

test-amplification: $(BINARY)
	@bash tests/integration/test-no-ctxsw-amplification.sh

# test-hardware and test-target have stand-ins for the kernel's side; the tests
# of the files that V2.1 has too (perfev.c, resctrl.c and so on) are there.
tests/unit/test-sample:   $(SRC_DIR)/sample.c $(COMMON_DIR)/count.c
tests/unit/test-stall:    $(COMMON_DIR)/stall.c $(COMMON_DIR)/count.c $(COMMON_DIR)/procutil.c
tests/unit/test-hardware: $(COMMON_DIR)/hardware.c
tests/unit/test-target:   $(COMMON_DIR)/target.c $(COMMON_DIR)/perfev.c $(COMMON_DIR)/procutil.c

UNIT_TESTS  := $(addprefix tests/unit/test-,sample stall hardware target)

$(UNIT_TESTS): %: %.c tests/unit/check.h tests/unit/files.h $(HEADERS)
	@$(UNIT_CC) -o $@ $(filter %.c,$^) -lm

test-unit: $(UNIT_TESTS)
	@for t in $(UNIT_TESTS); do ./$$t || exit 1; done

test-full: test-unit test
	@bash tests/integration/test-no-ctxsw-amplification.sh
	@bash tests/integration/test-metrics-equivalence.sh

clean:
	rm -f $(BPF_OBJ) $(BPF_SKEL) $(VMLINUX_H)
	rm -f $(USER_OBJS) $(BINARY)
	rm -f $(UNIT_TESTS) $(SIM) $(FORKS)
