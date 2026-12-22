# Simorgh OS

Simorgh OS is a small, from-scratch x86 operating system by Mambo. It boots from a raw disk image, enters 32-bit protected mode, initializes a minimal kernel, and provides an interactive shell with a crash-resistant filesystem and a small network stack.

**Current version: 0.6.0**

Simorgh is an experimental project, not a replacement for Linux or Windows. Its goal is to make the path from boot sector to usable system understandable, testable, and gradually more capable.

## Why Simorgh?

I am building Simorgh to understand an operating system by building its layers myself: boot, interrupts, hardware I/O, a shell, storage, and networking. Terry Davis's independent approach to creating a personal operating system is an inspiration. Simorgh is its own project, with its own design and code.

The aim is not to add features as quickly as possible. Each layer should remain understandable, and new features should be built on a stable foundation.

## What's new in 0.6.0

- **Users and permissions**: accounts with hashed passwords, a protected `admin`, `su`, `sudo`, file owners and `chmod`.
- **ext2**: a second disk is mounted on `/home`, so files there survive reboots (uses [lwext4](https://github.com/gkostka/lwext4)).
- Kernel size limit of 640 sectors (320 KiB).

## What's new in 0.5.x

- **SimorghFS v3**: a crash-resistant filesystem (copy-on-write, checksummed, atomic commits).
- **Networking**: PCI scan, RTL8139 driver, ARP, IPv4, ICMP, UDP, DNS and DHCP.
- **New shell commands**: `get ping`, `get ip`, `get dhcp`, `get config`, `pci`, `net`, `nettest`.
- The kernel size limit was raised from 32 KiB to 62 KiB (124 sectors).

See [CHANGELOG.md](CHANGELOG.md) for details.

## How it works

1. `boot.asm` runs as a BIOS boot sector, reads the kernel from the disk image, sets up a GDT, and switches the CPU to 32-bit protected mode.
2. `kernel_entry.asm` clears the kernel's `.bss` section and calls `kernel_main()`.
3. The kernel initializes VGA text output, the keyboard, the interrupt table, a polled timer, the PCI bus, the network card (if present), and the shell.
4. Keyboard interrupts add key events to a queue. The main loop consumes those events and passes them to the shell.
5. The shell handles commands and line editing. File commands use SimorghFS; network commands use the network stack.

shell (ls, cat, write, ... get ping, get dhcp, ...)
| |
SimorghFS (fs.c) network stack (net.c)
| ARP / IPv4 / ICMP / UDP / DNS / DHCP
disk driver (disk.c) |
| RTL8139 driver (rtl8139.c)
| |
| PCI (pci.c) + timer (timer.c)
ATA PIO |


This is a deliberately small design. It is not yet a general-purpose operating system.

## Current capabilities

- BIOS boot into 32-bit protected mode.
- VGA text output and scrollback.
- Keyboard input, line editing, command history, and filename completion.
- An interactive shell with `help`, `info`, `ls`, `cat`, `write`, `mkdir`, `cd`, `pwd`, `mv`, `cp`, `rm`, and more.
- A persistent filesystem with files and directories (SimorghFS v3).
- Networking over an RTL8139 network card:
  - ping an IP address or a website name (`get ping google.com`),
  - look up the IP address of a website (`get ip <name>`),
  - get an address, gateway and DNS server from the network with DHCP.
- Build-time checks for boot-sector size, boot signature, and kernel size.

## Shell commands (new in 0.5.x)

| Command | What it does |
|---|---|
| `get ping <ip or website>` | Sends 4 ICMP echo requests and prints round-trip times |
| `get ip <website>` | Looks up the IPv4 address of a website through DNS |
| `get dhcp` | Asks the network for an IP address, gateway and DNS server |
| `get config` | Shows the current IP, mask, gateway, DNS and MAC address |
| `pci` | Lists the PCI devices |
| `net` | Shows network card information |
| `nettest` | Sends an ARP request to the QEMU gateway to test the card |
| `fstest` | Runs the filesystem self-test, including simulated power loss |

## SimorghFS v3: crash-resistant by design

Older versions overwrote a file in place, so a reboot, panic, or disk error in the middle of a write could destroy both the new and the old content. SimorghFS v3 avoids that:

- **Copy-on-write.** Every file has two data slots (A/B). A write goes to the inactive slot, so the previous content stays valid.
- **Atomic commit.** A change only exists once a new copy of the file table is written and verified. The table has two copies, written alternately, each with a generation number and a CRC32.
- **Recovery at boot.** The newest valid table copy wins; a half-written copy fails its checksum and is ignored.
- **Checksums on data.** Every file has a CRC32 that is verified on read.
- **Cache flush.** The driver sends the ATA `CACHE FLUSH` command before and after the table is written.
- **Rollback.** If a commit fails, the in-memory table is restored.

`fstest` simulates a power cut at different points during an overwrite and checks that the file is always either the old or the new content. This has been tested in QEMU. It has not been tested on real disks, so do not trust it with data you care about.

## Networking

The network stack is small and polling-based (no network interrupts). It targets QEMU's built-in "user" network by default:

| Setting | Default (used when DHCP does not answer) |
|---|---|
| IP address | `10.0.2.15` |
| Gateway | `10.0.2.2` |
| DNS server | `10.0.2.3` |

At boot, Simorgh asks for an address with DHCP and replaces these defaults with what the network provides. `make run` starts QEMU with an emulated RTL8139 card.

Try it:

get config
get ping 10.0.2.2
get ping google.com
get ip wikipedia.org


Supported: IPv4, ARP, ICMP echo, UDP, DNS (A records), DHCP (no lease renewal). Not supported yet: TCP, IPv6, Wi-Fi, and network cards other than the RTL8139.

## Build and run

You need an `i686-elf` cross-toolchain, NASM, GNU Make, `objcopy`, QEMU (`qemu-system-x86_64`) and, for the second disk, `mkfs.ext2`.

```sh
make
make run
```

`make` produces `os-image.bin`. A rebuild only rewrites the boot sector and kernel, so users and files are kept; `make fresh` starts from an empty disk.

To keep files in `/home`, create an ext2 disk once and start with it:

```sh
dd if=/dev/zero of=ext2.img bs=1M count=64
mkfs.ext2 -b 1024 ext2.img
make run2
```

The bootloader can load at most 640 kernel sectors (320 KiB). The build check rejects a larger kernel.

To test the "no internet" behavior, run QEMU with a restricted network:

```sh
qemu-system-x86_64 -drive file=os-image.bin,format=raw -netdev user,id=n0,restrict=on -device rtl8139,netdev=n0
```

## Project layout

| File | Purpose |
|---|---|
| `boot.asm`, `boot_config.inc` | BIOS boot sector and kernel loader |
| `kernel_entry.asm`, `kernel.c`, `linker.ld` | Kernel entry, startup order, memory layout |
| `screen.c`, `keyboard.c`, `idt.c`, `isr*.asm` | VGA text, keyboard, interrupts |
| `shell.c` | Shell and commands |
| `disk.c` | ATA PIO driver (read, write, cache flush) |
| `fs.c` | SimorghFS v3 |
| `vfs.c`, `tmpfs.c`, `devfs.c`, `ext2vfs.c` | Virtual file system and its drivers |
| `lwext4/` | Vendored ext2 library and glue |
| `users.c` | Accounts and passwords |
| `io.h`, `fmt.c` | Port I/O helpers, number printing |
| `timer.c` | Timer based on reading the PIT |
| `pci.c` | PCI bus scan |
| `rtl8139.c` | RTL8139 network card driver |
| `net.c` | ARP, IPv4, ICMP, UDP, DNS, DHCP and the `get` commands |

## Limitations

- This is an early experimental system. Test it in QEMU; do not assume it is ready for everyday use or real hardware.
- `ls`, `cat` and `write` still use SimorghFS; use `vls`, `vcat` and `vwrite` for `/home` and other VFS paths.
- The network driver supports only the RTL8139, which is rare on real PCs. Most laptops need a different driver, and Wi-Fi is out of reach for now.
- DHCP leases are not renewed, and DNS results are not cached.
- SimorghFS has a small, fixed number of entries (12) and a fixed per-file size limit (8 KiB).
- There is no TCP or graphical desktop yet.

## Roadmap

- Move the shell's file commands to the VFS.
- Drivers for real network cards.
- TCP and a simple HTTP client.
- DHCP lease renewal and a DNS cache.
- A graphical interface.

## Author

Created by Mambo.
