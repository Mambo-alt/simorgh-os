#ifndef PCI_H
#define PCI_H

struct pci_dev {
    unsigned char bus;
    unsigned char dev;
    unsigned char fn;
    unsigned short vendor;
    unsigned short device;
    unsigned char class_code;
    unsigned char subclass;
};

unsigned int pci_read32(unsigned char bus, unsigned char dev, unsigned char fn, unsigned char off);
void pci_write32(unsigned char bus, unsigned char dev, unsigned char fn, unsigned char off, unsigned int val);

void pci_scan(void);
int  pci_find(unsigned short vendor, unsigned short device, struct pci_dev *out);
void pci_list(void);

#endif
