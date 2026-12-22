CROSS ?= i686-elf

CC      := $(CROSS)-gcc
LD      := $(CROSS)-ld
OBJCOPY := $(CROSS)-objcopy
NASM    := nasm

CFLAGS  := -m32 -ffreestanding -fno-pie -fno-stack-protector -Wall -Wextra

# lwext4: a vendored ext2/3/4 library (see lwext4/VERSION). Built small (-Os), ext2 only, no journal,
# no debug output, with its own error numbers and our libc stand-in headers in lwext4/port/include.
EXT4_SRCS  := $(wildcard lwext4/src/ext4*.c)
EXT4_OBJS  := $(EXT4_SRCS:.c=.o) lwext4/port/ext2fs.o lwext4/port/divdi3.o
EXT4_FLAGS := -m32 -ffreestanding -fno-pie -fno-stack-protector -Os -w \
              -Ilwext4/port/include -Ilwext4/include \
              -DCONFIG_USE_DEFAULT_CFG=1 -DCONFIG_EXT_FEATURE_SET_LVL=2 \
              -DCONFIG_JOURNALING_ENABLE=0 -DCONFIG_XATTR_ENABLE=0 -DCONFIG_EXTENTS_ENABLE=0 \
              -DCONFIG_HAVE_OWN_ERRNO=1 -DCONFIG_DEBUG_PRINTF=0 -DCONFIG_DEBUG_ASSERT=0 \
              -DCONFIG_BLOCK_DEV_ENABLE_STATS=0 -DCONFIG_BLOCK_DEV_CACHE_SIZE=16 \
              -DCONFIG_EXT4_BLOCKDEVS_COUNT=1 -DCONFIG_EXT4_MOUNTPOINTS_COUNT=1 \
              -DCONFIG_UNALIGNED_ACCESS=1
LDFLAGS := -T linker.ld

KERNEL_SECTORS ?= 640
SECTOR_SIZE    := 512
KERNEL_MAX     = $(shell echo $$(( $(KERNEL_SECTORS) * $(SECTOR_SIZE) )))
IMAGE_SIZE     := 5M

C_SOURCES := \
	screen.c \
	idt.c \
	gdt.c \
	trap.c \
	syscall.c \
	proc.c \
	elf.c \
	kstring.c \
	pipe.c \
	devfs.c \
	console.c \
	rtc.c \
	initrd.c \
	keyboard.c \
	disk.c \
	fmt.c \
	heap.c \
	pmm.c \
	vmm.c \
	sha256.c \
	users.c \
	permtest.c \
	ext2vfs.c \
	vfs.c \
	tmpfs.c \
	pci.c \
	timer.c \
	rtl8139.c \
	net.c \
	fs.c \
	shell.c \
	kernel.c

C_OBJECTS := $(C_SOURCES:.c=.o)

ASM_SOURCES := \
	kernel_entry.asm \
	idt_load.asm \
	traps.asm \
	initrd_data.asm \
	isr_kb.asm

ASM_OBJECTS := $(ASM_SOURCES:.asm=.o)

KERNEL_OBJECTS := \
	kernel_entry.o \
	kernel.o \
	screen.o \
	idt.o \
	idt_load.o \
	traps.o \
	trap.o \
	gdt.o \
	initrd_data.o \
	syscall.o \
	proc.o \
	elf.o \
	kstring.o \
	pipe.o \
	devfs.o \
	console.o \
	rtc.o \
	initrd.o \
	keyboard.o \
	isr_kb.o \
	disk.o \
	fmt.o \
	heap.o \
	pmm.o \
	vmm.o \
	sha256.o \
	users.o \
	permtest.o \
	ext2vfs.o \
	$(EXT4_OBJS) \
	vfs.o \
	tmpfs.o \
	pci.o \
	timer.o \
	rtl8139.o \
	net.o \
	fs.o \
	shell.o

USER_PROGS := hello forktest exectest pipetest memuser spin crash catline ls cat
USER_ELFS  := $(addprefix user/,$(addsuffix .elf,$(USER_PROGS)))
USER_CFLAGS := -m32 -ffreestanding -fno-pie -fno-stack-protector -fno-builtin -O1 -Wall -Wextra -Iuser

.PHONY: fresh run2 all run clean check

all: os-image.bin

# Every .o depends on every header: changing a struct in a header (like vnode_ops in vfs.h)
# must rebuild all the files that use it, or old objects would use the old layout and crash.
HEADERS := $(wildcard *.h)

%.o: %.c $(HEADERS)
	$(CC) $(CFLAGS) -Ilwext4/port -c $< -o $@

lwext4/%.o: lwext4/%.c
	$(CC) $(EXT4_FLAGS) -c $< -o $@

%.o: %.asm
	$(NASM) -f elf32 $< -o $@

user/%.o: user/%.c user/ulib.h
	$(CC) $(USER_CFLAGS) -c $< -o $@

user/%.elf: user/%.o
	$(LD) -m elf_i386 -n -Ttext=0x08048000 -e _start -o $@ $<

initrd_data.o: initrd_data.asm $(USER_ELFS)
	$(NASM) -f elf32 $< -o $@

kernel.elf: $(KERNEL_OBJECTS) linker.ld
	$(LD) $(LDFLAGS) -o $@ $(KERNEL_OBJECTS)

kernel.bin: kernel.elf
	$(OBJCOPY) -O binary $< $@

boot.bin: boot.asm
	$(NASM) -f bin $< -o $@

check: boot.bin kernel.bin
	@set -eu; \
	boot_size=$$(wc -c < boot.bin); \
	kernel_size=$$(wc -c < kernel.bin); \
	kernel_sectors=$$((($$kernel_size + 511) / 512)); \
	kernel_max=$$(( $(KERNEL_SECTORS) * 512 )); \
	signature=$$(od -An -t x1 -j 510 -N 2 boot.bin | tr -d '[:space:]'); \
	echo "check: boot.bin = $$boot_size bytes"; \
	echo "check: kernel.bin = $$kernel_size bytes"; \
	echo "check: kernel sectors = $$kernel_sectors"; \
	echo "check: loader limit = $(KERNEL_SECTORS) sectors ($$kernel_max bytes)"; \
	if [ "$$boot_size" -ne 512 ]; then \
	echo "error: boot.bin must be exactly 512 bytes"; \
	exit 1; \
	fi; \
	if [ "$$signature" != "55aa" ]; then \
	echo "error: boot.bin is missing signature 0xAA55"; \
	exit 1; \
	fi; \
	if [ "$$kernel_size" -gt "$$kernel_max" ]; then \
	echo "error: kernel.bin is too large for the bootloader"; \
	exit 1; \
	fi; \
	echo "ok: image layout is valid"

# Only the boot sector and kernel area are rewritten. The disk contents behind it
# (SimorghFS files, the user accounts) are kept, so a rebuild no longer wipes them.
# "make fresh" throws everything away and starts from an empty disk.
os-image.bin: boot.bin kernel.bin check
	@test -f $@ || truncate -s $(IMAGE_SIZE) $@
	cat boot.bin kernel.bin > boot-kernel.tmp
	truncate -s $$((( 1 + $(KERNEL_SECTORS) ) * 512)) boot-kernel.tmp
	dd if=boot-kernel.tmp of=$@ conv=notrunc status=none
	rm -f boot-kernel.tmp
	truncate -s $(IMAGE_SIZE) $@

fresh:
	rm -f os-image.bin
	$(MAKE) os-image.bin

# The picture follows the window size: maximize the window (or press Ctrl+Alt+F) to make it big.
# Another display can be chosen with: make run QEMU_DISPLAY="-display sdl"
QEMU_DISPLAY ?= -display gtk,zoom-to-fit=on

run: os-image.bin
	qemu-system-x86_64 $(QEMU_DISPLAY) -drive file=os-image.bin,format=raw -netdev user,id=n0 -device rtl8139,netdev=n0

# like "run", but with ext2.img attached as the second disk (drive 1)
run2: os-image.bin
	qemu-system-x86_64 $(QEMU_DISPLAY) -drive file=os-image.bin,format=raw,if=ide,index=0 -drive file=ext2.img,format=raw,if=ide,index=1 -netdev user,id=n0 -device rtl8139,netdev=n0

clean:
	rm -f *.o *.bin *.elf os-image.bin user/*.o user/*.elf lwext4/src/*.o lwext4/port/*.o
