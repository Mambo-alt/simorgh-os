#include "rtl8139.h"
#include "pci.h"
#include "io.h"
#include "timer.h"
#include "screen.h"
#include "fmt.h"

/* Realtek RTL8139 driver (polling, no interrupts) */

#define RTL_VENDOR 0x10EC
#define RTL_DEVICE 0x8139

/* register offsets */
#define REG_IDR0    0x00
#define REG_TSD0    0x10
#define REG_TSAD0   0x20
#define REG_RBSTART 0x30
#define REG_CR      0x37
#define REG_CAPR    0x38
#define REG_IMR     0x3C
#define REG_ISR     0x3E
#define REG_RCR     0x44
#define REG_CONFIG1 0x52
#define REG_MSR     0x58

#define CR_BUFE 0x01
#define CR_TE   0x04
#define CR_RE   0x08
#define CR_RST  0x10

#define TSD_TOK 0x8000

/* accept broadcast + multicast + our own unicast, with WRAP */
#define RCR_VALUE 0x8E

#define RX_RING 8192
#define RX_SIZE (RX_RING + 16 + 1536)
#define TX_SIZE 1792

static unsigned char rx_buf[RX_SIZE] __attribute__((aligned(4)));
static unsigned char tx_buf[4][TX_SIZE] __attribute__((aligned(4)));

static int nic_ok = 0;
static unsigned short io = 0;
static unsigned char mac[6];
static unsigned int rx_off = 0;
static int tx_cur = 0;

static void rx_setup(void) {
    rx_off = 0;
    outl(io + REG_RBSTART, (unsigned int)rx_buf);
    outw(io + REG_IMR, 0x0000);
    outl(io + REG_RCR, RCR_VALUE);
    outb(io + REG_CR, CR_RE | CR_TE);
    outw(io + REG_CAPR, 0xFFF0);
}

int rtl8139_init(void) {
    struct pci_dev d;

    nic_ok = 0;
    if (pci_find(RTL_VENDOR, RTL_DEVICE, &d) != 0) return -1;

    /* enable I/O space + bus mastering (needed for DMA) */
    unsigned int cmd = pci_read32(d.bus, d.dev, d.fn, 0x04);
    pci_write32(d.bus, d.dev, d.fn, 0x04, cmd | 0x05);

    unsigned int bar0 = pci_read32(d.bus, d.dev, d.fn, 0x10);
    if (!(bar0 & 1)) return -1;
    io = (unsigned short)(bar0 & 0xFFFC);

    outb(io + REG_CONFIG1, 0x00);          /* power on */
    outb(io + REG_CR, CR_RST);             /* software reset */

    unsigned int timeout = 1000000;
    while (inb(io + REG_CR) & CR_RST) {
        if (--timeout == 0) return -1;
    }

    for (int i = 0; i < 6; i++) mac[i] = inb(io + REG_IDR0 + i);

    tx_cur = 0;
    rx_setup();
    nic_ok = 1;
    return 0;
}

int rtl8139_present(void) {
    return nic_ok;
}

void rtl8139_get_mac(unsigned char out[6]) {
    for (int i = 0; i < 6; i++) out[i] = mac[i];
}

int rtl8139_send(const unsigned char *frame, unsigned int len) {
    if (!nic_ok || len == 0 || len > 1514) return -1;

    unsigned int n = (len < 60) ? 60 : len;     /* minimum Ethernet frame */
    for (unsigned int i = 0; i < len; i++) tx_buf[tx_cur][i] = frame[i];
    for (unsigned int i = len; i < n; i++) tx_buf[tx_cur][i] = 0;

    outl(io + REG_TSAD0 + tx_cur * 4, (unsigned int)tx_buf[tx_cur]);
    outl(io + REG_TSD0 + tx_cur * 4, n);        /* writing the size starts the DMA */

    unsigned int t0 = timer_ticks();
    while (!(inl(io + REG_TSD0 + tx_cur * 4) & TSD_TOK)) {
        if (timer_ticks() - t0 > 120000u) return -1;    /* ~100 ms */
    }

    tx_cur = (tx_cur + 1) & 3;
    return 0;
}

int rtl8139_poll(unsigned char *buf, unsigned int cap) {
    if (!nic_ok) return 0;
    if (inb(io + REG_CR) & CR_BUFE) return 0;

    unsigned short status = *(volatile unsigned short *)(rx_buf + rx_off);
    unsigned short len    = *(volatile unsigned short *)(rx_buf + rx_off + 2);

    if (!(status & 0x0001) || len < 18 || len > 1518) {
        /* damaged ring: reset the receiver */
        outb(io + REG_CR, CR_TE);
        rx_setup();
        return 0;
    }

    unsigned int frame_len = (unsigned int)len - 4;      /* strip CRC */
    unsigned int n = (frame_len > cap) ? cap : frame_len;
    for (unsigned int i = 0; i < n; i++) buf[i] = rx_buf[rx_off + 4 + i];

    rx_off = (rx_off + len + 4 + 3) & ~3u;
    if (rx_off >= RX_RING) rx_off -= RX_RING;

    outw(io + REG_CAPR, (unsigned short)(rx_off - 16));
    outw(io + REG_ISR, 0x0005);                          /* ack ROK + TOK */
    return (int)n;
}

static void print_mac(const unsigned char *m) {
    for (int i = 0; i < 6; i++) {
        if (i) print(":");
        print_hex(m[i], 2);
    }
}

void rtl8139_print_info(void) {
    if (!nic_ok) {
        print("No RTL8139 network card found.\n");
        print("Start the OS with 'make run' (it adds the virtual card).\n");
        return;
    }
    print("Card: Realtek RTL8139\n");
    print("MAC:  ");
    print_mac(mac);
    print("\n");
    print("I/O:  0x");
    print_hex(io, 4);
    print("\n");
    print("Link: ");
    print((inb(io + REG_MSR) & 0x04) ? "down\n" : "up\n");
}

void rtl8139_arp_test(void) {
    static unsigned char frame[42];
    static unsigned char rx[1600];

    if (!nic_ok) {
        print("No network card.\n");
        return;
    }

    /* Ethernet header */
    for (int i = 0; i < 6; i++) frame[i] = 0xFF;             /* broadcast */
    for (int i = 0; i < 6; i++) frame[6 + i] = mac[i];
    frame[12] = 0x08; frame[13] = 0x06;                      /* ARP */

    /* ARP request: who has 10.0.2.2, tell 10.0.2.15 */
    frame[14] = 0x00; frame[15] = 0x01;                      /* hardware: Ethernet */
    frame[16] = 0x08; frame[17] = 0x00;                      /* protocol: IPv4 */
    frame[18] = 6;    frame[19] = 4;
    frame[20] = 0x00; frame[21] = 0x01;                      /* request */
    for (int i = 0; i < 6; i++) frame[22 + i] = mac[i];
    frame[28] = 10; frame[29] = 0; frame[30] = 2; frame[31] = 15;
    for (int i = 0; i < 6; i++) frame[32 + i] = 0;
    frame[38] = 10; frame[39] = 0; frame[40] = 2; frame[41] = 2;

    while (rtl8139_poll(rx, sizeof(rx)) > 0) { }             /* drop old frames */

    print("Sending ARP request for 10.0.2.2 ...\n");
    if (rtl8139_send(frame, sizeof(frame)) != 0) {
        print("Send failed.\n");
        return;
    }

    int other = 0;
    unsigned int t0 = timer_ticks();
    while (timer_ticks() - t0 < 2400000u) {                  /* ~2 seconds */
        int n = rtl8139_poll(rx, sizeof(rx));
        if (n <= 0) continue;

        if (n >= 42 && rx[12] == 0x08 && rx[13] == 0x06 &&
            rx[20] == 0x00 && rx[21] == 0x02 &&
            rx[28] == 10 && rx[29] == 0 && rx[30] == 2 && rx[31] == 2) {
            print("ARP reply: 10.0.2.2 is at ");
            print_mac(rx + 22);
            print("\n");
            print("Network card works: send and receive OK.\n");
            return;
        }
        other++;
    }

    print("No ARP reply (other frames seen: ");
    print_dec((unsigned int)other);
    print(")\n");
}

int rtl8139_link_up(void) {
    if (!nic_ok) return 0;
    return (inb(io + REG_MSR) & 0x04) ? 0 : 1;
}
