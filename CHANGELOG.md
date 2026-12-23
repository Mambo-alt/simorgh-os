# Changelog

## 0.6.1 - 2026-12-24

### Added
- `vfs_rename` in the VFS, with rename support in tmpfs and SimorghFS (`/sfs`).
- Shell: `mkdir`, `rm` and `mv` now work on the VFS (relative paths, `.` and `..`).
- Readable error messages for busy, cross-device, invalid argument and unsupported operations.

## 0.6.0 - 2026-12-22

### Added
- Paging, a kernel heap, user-mode processes with system calls, and a virtual file system.
- Users with hashed passwords, a password-protected `admin`, `su`, `sudo`, `passwd`, file ownership and permissions.
- ext2 support through lwext4: a second disk is mounted on `/home`.

### Changed
- Kernel size limit raised to 640 sectors (320 KiB).
- A rebuild keeps the data on the disk image.

## 0.5.5 - 2026-11-09

### Added
- DHCP client: Simorgh asks the network for an IP address, subnet mask, gateway and DNS server at boot. If no DHCP server answers, it keeps the QEMU defaults (`10.0.2.15`).
- `get dhcp` to ask for an address again, and `get config` to show the current network settings.
- A DNS server outside the local subnet is now reached through the gateway.

### Changed
- Kernel size limit raised from 120 to 124 sectors (62 KiB).

## 0.5.4

### Added
- UDP and a DNS resolver (A records, UDP port 53). Names with CNAME records and compressed answers are handled.
- `get ping <website>` and `get ip <website>`.
- Validation of website names and clear errors for unknown names, DNS failures and missing DNS servers.

### Changed
- Kernel size limit raised from 96 to 120 sectors.

## 0.5.3

### Added
- ARP (with a small cache), IPv4 and ICMP echo.
- `get ping <ip address>` with round-trip times and statistics.
- Error messages for: no network card, cable unplugged, no gateway reply, no internet access, destination unreachable and invalid addresses.

## 0.5.2

### Added
- PCI bus scan and the `pci` command.
- A timer based on polling the PIT (no interrupts needed).
- RTL8139 network card driver (polling) and the `net` and `nettest` commands.
- `make run` now starts QEMU with a virtual RTL8139 network card.

## 0.5.1

### Added
- ATA `CACHE FLUSH` (`ata_flush`), used before and after the filesystem table is written.

### Changed
- Kernel size limit raised from 64 to 96 sectors.

## 0.5.0

### Changed
- New filesystem, SimorghFS v3: copy-on-write file slots, two alternating table copies with generation numbers and CRC32, per-file checksums, rollback after a failed commit, and recovery at boot.
- The filesystem area moved from LBA 1000 to LBA 2000. Files from older versions are not visible.
- `fstest` now includes simulated power loss, rollback and corruption tests, and can be run repeatedly.

### Fixed
- A reboot, panic or disk error during a file write could destroy both the old and the new content of the file.

## 0.4.1

- Starting point of this changelog.
