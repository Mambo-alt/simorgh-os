#include "pci.h"
#include "io.h"
#include "screen.h"
#include "fmt.h"

#define PCI_MAX_DEVS 32
#define PCI_MAX_BUS  16

static struct pci_dev devs[PCI_MAX_DEVS];
static int ndevs = 0;

unsigned int pci_read32(unsigned char bus, unsigned char dev, unsigned char fn, unsigned char off) {
    unsigned int addr = 0x80000000u
                      | ((unsigned int)bus << 16)
                      | ((unsigned int)dev << 11)
                      | ((unsigned int)fn  << 8)
                      | (off & 0xFC);
    outl(0xCF8, addr);
    return inl(0xCFC);
}

void pci_write32(unsigned char bus, unsigned char dev, unsigned char fn, unsigned char off, unsigned int val) {
    unsigned int addr = 0x80000000u
                      | ((unsigned int)bus << 16)
                      | ((unsigned int)dev << 11)
                      | ((unsigned int)fn  << 8)
                      | (off & 0xFC);
    outl(0xCF8, addr);
    outl(0xCFC, val);
}

void pci_scan(void) {
    ndevs = 0;
    for (int bus = 0; bus < PCI_MAX_BUS; bus++) {
        for (int dev = 0; dev < 32; dev++) {
            unsigned int id0 = pci_read32((unsigned char)bus, (unsigned char)dev, 0, 0x00);
            if ((id0 & 0xFFFF) == 0xFFFF) continue;

            unsigned int hdr = pci_read32((unsigned char)bus, (unsigned char)dev, 0, 0x0C);
            int nfn = ((hdr >> 16) & 0x80) ? 8 : 1;

            for (int fn = 0; fn < nfn; fn++) {
                unsigned int id = pci_read32((unsigned char)bus, (unsigned char)dev, (unsigned char)fn, 0x00);
                if ((id & 0xFFFF) == 0xFFFF) continue;
                if (ndevs >= PCI_MAX_DEVS) return;

                unsigned int cls = pci_read32((unsigned char)bus, (unsigned char)dev, (unsigned char)fn, 0x08);
                devs[ndevs].bus        = (unsigned char)bus;
                devs[ndevs].dev        = (unsigned char)dev;
                devs[ndevs].fn         = (unsigned char)fn;
                devs[ndevs].vendor     = (unsigned short)(id & 0xFFFF);
                devs[ndevs].device     = (unsigned short)(id >> 16);
                devs[ndevs].class_code = (unsigned char)(cls >> 24);
                devs[ndevs].subclass   = (unsigned char)(cls >> 16);
                ndevs++;
            }
        }
    }
}

int pci_find(unsigned short vendor, unsigned short device, struct pci_dev *out) {
    for (int i = 0; i < ndevs; i++) {
        if (devs[i].vendor == vendor && devs[i].device == device) {
            *out = devs[i];
            return 0;
        }
    }
    return -1;
}

void pci_list(void) {
    if (ndevs == 0) {
        print("No PCI devices found.\n");
        return;
    }
    for (int i = 0; i < ndevs; i++) {
        print_hex(devs[i].bus, 2);
        print(":");
        print_hex(devs[i].dev, 2);
        print(".");
        print_hex(devs[i].fn, 1);
        print("  ");
        print_hex(devs[i].vendor, 4);
        print(":");
        print_hex(devs[i].device, 4);
        print("  class ");
        print_hex(devs[i].class_code, 2);
        print(".");
        print_hex(devs[i].subclass, 2);
        print("\n");
    }
}
