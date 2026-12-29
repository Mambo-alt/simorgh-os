<p align="center">
  <img src="assets/simorgh-dark.webp" alt="Simorgh OS" width="720">
</p>

<h1 align="center">Simorgh OS</h1>

<p align="center">
  <b>A small x86 operating system, written from scratch.</b><br>
  Named after the legendary Persian bird. Built in C and Assembly.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/version-0.6.1-e8b84a?style=flat-square" alt="version 0.6.1">
  <img src="https://img.shields.io/badge/arch-x86%20(32--bit)-9a6a1c?style=flat-square" alt="x86 32-bit">
  <img src="https://img.shields.io/badge/license-GPL--2.0--or--later-555?style=flat-square" alt="GPL-2.0-or-later">
  <img src="https://img.shields.io/badge/runs%20on-QEMU-333?style=flat-square" alt="QEMU">
</p>

<p align="center">
  <img src="assets/screenshot.png" alt="Simorgh booting in QEMU" width="860">
</p>

Simorgh OS boots from a raw disk image, enters 32-bit protected mode, starts a minimal kernel, and gives you an interactive shell, a crash-resistant filesystem, users and permissions, ext2 storage, and a small network stack.

Simorgh is an experimental project, not a replacement for Linux or Windows. Its goal is to make the path from boot sector to usable system understandable, testable, and gradually more capable.

## Highlights

- **Boots from a BIOS boot sector** into 32-bit protected mode, with paging and a kernel heap.
- **User mode (Ring 3)** processes with system calls.
- **Users and permissions:** hashed passwords, a protected `admin`, `su`, `sudo`, file owners and `chmod`.
- **Three filesystems under one VFS:** tmpfs, SimorghFS (crash-resistant, written from scratch) and ext2 on `/home` (through [lwext4](https://github.com/gkostka/lwext4)).
- **Networking:** RTL8139 driver, ARP, IPv4, ICMP, UDP, DNS and DHCP. `get ping google.com` works.
- **A real shell** with line editing, history, filename completion and scrollback.

## Quick start

You need an `i686-elf` cross-toolchain, NASM, GNU Make, `objcopy` and QEMU (`qemu-system-x86_64`).

```sh
git clone https://github.com/Mambo-alt/simorgh-os
cd simorgh-os
make
make run
```

Simorgh starts a live session as `admin`. Type `help` to see the commands.

For files in `/home` that survive reboots, create an ext2 disk once (needs `mkfs.ext2`) and start with it:

```sh
dd if=/dev/zero of=ext2.img bs=1M count=64
mkfs.ext2 -b 1024 ext2.img
make run2
```

`make` produces `os-image.bin`. A rebuild only rewrites the boot sector and kernel, so users and files are kept; `make fresh` starts from an empty disk. The bootloader can load at most 640 kernel sectors (320 KiB), and the build rejects a larger kernel.

## Try it

```
get config
get ping 10.0.2.2
get ping google.com
get ip wikipedia.org
useradd mambo
passadd mambo
login mambo
```

## Why Simorgh?

I am building Simorgh to understand an operating system by building its layers myself: boot, interrupts, hardware I/O, a shell, storage, and networking. Terry Davis's independent approach to creating a personal operating system is an inspiration. Simorgh is its own project, with its own design and code.

The aim is not to add features as quickly as possible. Each layer should remain understandable, and new features should be built on a stable foundation.

## What's new

- **0.6.1:** `mkdir`, `rm` and `mv` work on the VFS; rename support in tmpfs and SimorghFS; tidier boot messages.
- **0.6.0:** paging, kernel heap, user-mode processes, VFS, users and permissions, ext2 on `/home`.
- **0.5.x:** SimorghFS v3, PCI, RTL8139, ARP, IPv4, ICMP, UDP, DNS and DHCP.

See [CHANGELOG.md](CHANGELOG.md) for details.

## How it works

1. `boot.asm` runs as a BIOS boot sector, reads the kernel from the disk image, sets up a GDT, and switches the CPU to 32-bit protected mode.
2. `kernel_entry.asm` clears the kernel's `.bss` section and calls `kernel_main()`.
3. The kernel initializes VGA text output, the keyboard, the interrupt table, a polled timer, the PCI bus, the network card (if present), and the shell.
4. Keyboard interrupts add key events to a queue. The main loop consumes those events and passes them to the shell.
5. The shell handles commands and line editing. File commands go through the VFS (tmpfs, SimorghFS and ext2); network commands use the network stack.

```
shell (ls, cat, cd, ... get ping, get dhcp, ...)
   |                                    |
VFS (vfs.c)                       network stack (net.c)
 |- tmpfs on /                    ARP / IPv4 / ICMP / UDP / DNS / DHCP
 |- SimorghFS (fs.c) on /sfs            |
 |- ext2 (lwext4) on /home        RTL8139 driver (rtl8139.c)
   |                                    |
disk driver (disk.c, ATA PIO)     PCI (pci.c) + timer (timer.c)
```

This is a deliberately small design. It is not yet a general-purpose operating system.

## Shell commands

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

File and user commands include `ls`, `cat`, `write`, `mkdir`, `cd`, `pwd`, `mv`, `cp`, `rm`, `useradd`, `passadd`, `login`, `su` and `sudo`. Type `help` for the full list.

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

Supported: IPv4, ARP, ICMP echo, UDP, DNS (A records), DHCP (no lease renewal). Not supported yet: TCP, IPv6, Wi-Fi, and network cards other than the RTL8139.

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
- The network driver supports only the RTL8139, which is rare on real PCs. Most laptops need a different driver, and Wi-Fi is out of reach for now.
- DHCP leases are not renewed, and DNS results are not cached.
- SimorghFS has a small, fixed number of entries (12) and a fixed per-file size limit (8 KiB).
- There is no TCP or graphical desktop yet.

## Roadmap

- [x] Users, permissions and `sudo`
- [x] ext2 on `/home`
- [x] Shell file commands on the VFS, with a current directory
- [ ] Drivers for real network cards
- [ ] TCP and a simple HTTP client
- [ ] DHCP lease renewal and a DNS cache
- [ ] A graphical interface

## License

Simorgh's own code is licensed under **GPL-2.0-or-later** (see [LICENSE](LICENSE)). The vendored `lwext4/` library keeps its own license.

## Author

Created by **Mambo**.
