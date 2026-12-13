# Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
# stub.bin = stub.asm + hv.c (the hypervisor), flat and position independent
CFLAGS = -O2 -ffreestanding -fno-stack-protector -fpie -fno-plt -mno-red-zone \
	-mgeneral-regs-only -fno-asynchronous-unwind-tables -fvisibility=hidden -Wall -Wextra -Wno-unused-parameter

all: stub.bin ps4-uefi-boot ps4-vdisk

stub.o: stub.asm
	nasm -f elf64 -l stub.lst -o $@ $<
hv.o: hv.c wifi.c vdisk.c vdisk.h aeskey.c acpi/dsdt.h
	gcc $(CFLAGS) -c -o $@ $<
aes.o: aes.asm
	nasm -f elf64 -o $@ $<
stub.elf: stub.o hv.o aes.o stub.ld
	ld -T stub.ld -nostdlib -static --no-relax -o $@ stub.o hv.o aes.o
	@if readelf -r hv.o | grep -E 'R_X86_64_(64|32S?) '; then echo "absolute relocations in hv.o"; rm -f $@; exit 1; fi
stub.bin: stub.elf
	objcopy -O binary -j .all $< $@
	@ls -l $@
ps4-uefi-boot: ps4-uefi-boot.c vdisk.h
	gcc -O2 -static -Wall -o $@ $<
clean:
	rm -f stub.o hv.o aes.o stub.elf stub.bin stub.lst
ps4-vdisk: ps4-vdisk.c vdisk.h
	gcc -O2 -static -Wall -o $@ $<
