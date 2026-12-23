TOOLPREFIX ?= $(if $(shell command -v riscv64-linux-gnu-gcc),riscv64-linux-gnu-,riscv64-unknown-linux-gnu-)
CC := $(TOOLPREFIX)gcc
CFLAGS := -static -ggdb
QEMU := qemu-riscv64
GDBPORT = $(shell expr `id -u` % 5000 + 25000)

SRC ?= $(or $(wildcard output.s),all_in_one.s)
EXE := $(SRC:.s=.elf)
EXPECTED ?= 20

.PHONY: qemu qemu-gdb elf clean

qemu: $(EXE)
	@status=0; $(QEMU) $< || status=$$?; \
	echo "QEMU exit status = $$status"; \
	test "$$status" -eq "$(EXPECTED)"

qemu-gdb: $(EXE)
	@echo "[*] Starting QEMU with GDB on port $(GDBPORT)..."
	$(QEMU) -g $(GDBPORT) $<

elf: $(EXE)

# Some cross compilers ship without a static C library.
ifneq ($(wildcard $(shell $(CC) $(CFLAGS) -print-file-name=libc.a 2>/dev/null)),)
$(EXE): main.c $(SRC)
	$(CC) $(CFLAGS) $^ -o $@
else
$(EXE): start.o $(SRC:.s=.o)
	ld.lld -m elf64lriscv -o $@ $^

%.o: %.s
	llvm-mc -triple=riscv64 -mattr=+m -filetype=obj $< -o $@
endif

all_in_one.s: ../test/all_in_one.rs ../build/toy_compiler
	../build/toy_compiler --asm -i $< -o all_in_one

../build/toy_compiler:
	$(MAKE) -C .. all

clean:
	rm -f *.elf start.o output.o all_in_one.o all_in_one.s symbol.txt
