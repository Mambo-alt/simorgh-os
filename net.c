#include "net.h"
#include "rtl8139.h"
#include "timer.h"
#include "screen.h"
#include "fmt.h"

/* Minimal network stack: Ethernet + ARP + IPv4 + ICMP echo (ping) + UDP + DNS + DHCP.

   The settings below are only the DEFAULTS (they match QEMU's built-in "user"
   network). DHCP replaces them with what the real network tells us. */

static unsigned char my_ip[4]   = {10, 0, 2, 15};
static unsigned char gw_ip[4]   = {10, 0, 2, 2};
static unsigned char netmask[4] = {255, 255, 255, 0};
static unsigned char dns_ip[4]  = {10, 0, 2, 3};

static int  dhcp_ok = 0;                 /* 1 = settings came from a DHCP server */
static unsigned char dhcp_server[4];
static unsigned int  dhcp_lease = 0;     /* seconds, 0xFFFFFFFF = infinite */

#define MS(x)             ((x) * 1193u)       /* PIT ticks per millisecond */
#define ARP_TRIES         3
#define ARP_WAIT_MS       1000
#define PING_COUNT        4
#define PING_TIMEOUT_MS   2000
#define PING_PAYLOAD      32
#define ICMP_ID           0x5349
#define DNS_TRIES         3
#define DNS_WAIT_MS       1500
#define DNS_PORT          53
#define DHCP_SERVER_PORT  67
#define DHCP_CLIENT_PORT  68

#define ARP_CACHE_SIZE 4

static unsigned char txf[640];
static unsigned char rxf[1600];
static unsigned char my_mac[6];
static unsigned short ip_id = 1;

static unsigned char arp_ip[ARP_CACHE_SIZE][4];
static unsigned char arp_mac[ARP_CACHE_SIZE][6];
static unsigned char arp_used[ARP_CACHE_SIZE];
static int arp_next = 0;

/* ---------- helpers ---------- */

static int ip_eq(const unsigned char *a, const unsigned char *b) {
    for (int i = 0; i < 4; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static int ip_is_zero(const unsigned char *a) {
    return (a[0] | a[1] | a[2] | a[3]) == 0;
}

static void ip_copy(unsigned char *dst, const unsigned char *src) {
    for (int i = 0; i < 4; i++) dst[i] = src[i];
}

static int on_link(const unsigned char *ip) {
    for (int i = 0; i < 4; i++) {
        if ((ip[i] & netmask[i]) != (my_ip[i] & netmask[i])) return 0;
    }
    return 1;
}

static unsigned short checksum(const unsigned char *d, unsigned int n) {
    unsigned int sum = 0;
    while (n > 1) {
        sum += ((unsigned int)d[0] << 8) | d[1];
        d += 2;
        n -= 2;
    }
    if (n) sum += (unsigned int)d[0] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (unsigned short)~sum;
}

static void print_ip(const unsigned char *ip) {
    for (int i = 0; i < 4; i++) {
        if (i) print(".");
        print_dec(ip[i]);
    }
}

/* prints microseconds as milliseconds with one decimal, e.g. "0.8 ms" */
static void print_ms(unsigned int us) {
    print_dec(us / 1000);
    print(".");
    print_dec((us % 1000) / 100);
    print(" ms");
}

/* ---------- ARP ---------- */

static void arp_cache_put(const unsigned char *ip, const unsigned char *mac) {
    int slot = -1;
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_used[i] && ip_eq(arp_ip[i], ip)) { slot = i; break; }
    }
    if (slot < 0) {
        slot = arp_next;
        arp_next = (arp_next + 1) % ARP_CACHE_SIZE;
    }
    for (int i = 0; i < 4; i++) arp_ip[slot][i] = ip[i];
    for (int i = 0; i < 6; i++) arp_mac[slot][i] = mac[i];
    arp_used[slot] = 1;
}

static int arp_cache_get(const unsigned char *ip, unsigned char *mac) {
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (arp_used[i] && ip_eq(arp_ip[i], ip)) {
            for (int j = 0; j < 6; j++) mac[j] = arp_mac[i][j];
            return 1;
        }
    }
    return 0;
}

/* op 1 = request (broadcast), op 2 = reply (unicast to tmac) */
static int send_arp(unsigned short op, const unsigned char *tip, const unsigned char *tmac) {
    unsigned char *f = txf;

    for (int i = 0; i < 6; i++) f[i] = (op == 1) ? 0xFF : tmac[i];
    for (int i = 0; i < 6; i++) f[6 + i] = my_mac[i];
    f[12] = 0x08; f[13] = 0x06;

    f[14] = 0x00; f[15] = 0x01;          /* Ethernet */
    f[16] = 0x08; f[17] = 0x00;          /* IPv4 */
    f[18] = 6;    f[19] = 4;
    f[20] = (unsigned char)(op >> 8);
    f[21] = (unsigned char)(op & 0xFF);
    for (int i = 0; i < 6; i++) f[22 + i] = my_mac[i];
    for (int i = 0; i < 4; i++) f[28 + i] = my_ip[i];
    for (int i = 0; i < 6; i++) f[32 + i] = (op == 1) ? 0 : tmac[i];
    for (int i = 0; i < 4; i++) f[38 + i] = tip[i];

    return rtl8139_send(f, 42);
}

static void handle_arp(const unsigned char *f, int n) {
    if (n < 42) return;
    if (!(f[14] == 0x00 && f[15] == 0x01 && f[16] == 0x08 && f[17] == 0x00)) return;
    if (!ip_eq(f + 38, my_ip)) return;                   /* not for us */

    unsigned short op = (unsigned short)((f[20] << 8) | f[21]);
    arp_cache_put(f + 28, f + 22);                       /* learn sender */

    if (op == 1) send_arp(2, f + 28, f + 22);            /* answer "who has my IP?" */
}

static int arp_resolve(const unsigned char *ip, unsigned char *mac) {
    if (arp_cache_get(ip, mac)) return 0;

    for (int attempt = 0; attempt < ARP_TRIES; attempt++) {
        if (send_arp(1, ip, 0) != 0) return -1;

        unsigned int t0 = timer_ticks();
        while (timer_ticks() - t0 < MS(ARP_WAIT_MS)) {
            int n = rtl8139_poll(rxf, sizeof(rxf));
            if (n <= 0) continue;
            if (n >= 14 && rxf[12] == 0x08 && rxf[13] == 0x06) {
                handle_arp(rxf, n);
                if (arp_cache_get(ip, mac)) return 0;
            }
        }
    }
    return -1;
}

/* ---------- ICMP echo ---------- */

static int send_ip_packet(const unsigned char *src_ip, const unsigned char *dst_ip,
                          const unsigned char *dst_mac, unsigned char proto,
                          const unsigned char *payload, unsigned int plen) {
    unsigned char *f = txf;
    unsigned int ip_len = 20 + plen;

    if (14 + ip_len > sizeof(txf)) return -1;

    /* Ethernet */
    for (int i = 0; i < 6; i++) f[i] = dst_mac[i];
    for (int i = 0; i < 6; i++) f[6 + i] = my_mac[i];
    f[12] = 0x08; f[13] = 0x00;

    /* IPv4 header */
    unsigned char *ip = f + 14;
    ip[0] = 0x45;
    ip[1] = 0;
    ip[2] = (unsigned char)(ip_len >> 8);
    ip[3] = (unsigned char)(ip_len & 0xFF);
    ip[4] = (unsigned char)(ip_id >> 8);
    ip[5] = (unsigned char)(ip_id & 0xFF);
    ip_id++;
    ip[6] = 0; ip[7] = 0;
    ip[8] = 64;                                         /* TTL */
    ip[9] = proto;
    ip[10] = 0; ip[11] = 0;
    for (int i = 0; i < 4; i++) ip[12 + i] = src_ip[i];
    for (int i = 0; i < 4; i++) ip[16 + i] = dst_ip[i];
    unsigned short ic = checksum(ip, 20);
    ip[10] = (unsigned char)(ic >> 8);
    ip[11] = (unsigned char)(ic & 0xFF);

    for (unsigned int i = 0; i < plen; i++) ip[20 + i] = payload[i];

    return rtl8139_send(f, 14 + ip_len);
}

static int send_echo(const unsigned char *dst_ip, const unsigned char *dst_mac, unsigned short seq) {
    unsigned char icmp[8 + PING_PAYLOAD];

    icmp[0] = 8;                                        /* echo request */
    icmp[1] = 0;
    icmp[2] = 0; icmp[3] = 0;
    icmp[4] = (unsigned char)(ICMP_ID >> 8);
    icmp[5] = (unsigned char)(ICMP_ID & 0xFF);
    icmp[6] = (unsigned char)(seq >> 8);
    icmp[7] = (unsigned char)(seq & 0xFF);
    for (int i = 0; i < PING_PAYLOAD; i++) icmp[8 + i] = (unsigned char)('a' + (i % 23));
    unsigned short cc = checksum(icmp, sizeof(icmp));
    icmp[2] = (unsigned char)(cc >> 8);
    icmp[3] = (unsigned char)(cc & 0xFF);

    return send_ip_packet(my_ip, dst_ip, dst_mac, 1, icmp, sizeof(icmp));
}

#define WAIT_TIMEOUT 0
#define WAIT_REPLY   1
#define WAIT_UNREACH 2

static int wait_echo(unsigned short seq, const unsigned char *target, unsigned int t_send,
                     unsigned int *rtt_us, unsigned int *ttl, unsigned int *bytes,
                     unsigned char *from) {
    while (timer_ticks() - t_send < MS(PING_TIMEOUT_MS)) {
        int n = rtl8139_poll(rxf, sizeof(rxf));
        if (n <= 0) continue;

        if (n >= 14 && rxf[12] == 0x08 && rxf[13] == 0x06) {
            handle_arp(rxf, n);
            continue;
        }
        if (n < 14 + 20 + 8) continue;
        if (!(rxf[12] == 0x08 && rxf[13] == 0x00)) continue;

        unsigned char *ip = rxf + 14;
        if ((ip[0] >> 4) != 4) continue;
        unsigned int ihl = (unsigned int)(ip[0] & 0x0F) * 4;
        if (ihl < 20 || 14 + ihl + 8 > (unsigned int)n) continue;
        if (ip[9] != 1) continue;                                /* not ICMP */
        if (!ip_eq(ip + 16, my_ip)) continue;                    /* not for us */

        unsigned char *ic = ip + ihl;

        if (ic[0] == 0) {                                        /* echo reply */
            unsigned int id = ((unsigned int)ic[4] << 8) | ic[5];
            unsigned int sq = ((unsigned int)ic[6] << 8) | ic[7];
            if (id != ICMP_ID || sq != seq) continue;
            if (!ip_eq(ip + 12, target)) continue;

            unsigned int tot = ((unsigned int)ip[2] << 8) | ip[3];
            *bytes = (tot >= ihl + 8) ? (tot - ihl - 8) : 0;
            *ttl = ip[8];
            *rtt_us = timer_us_since(t_send);
            for (int i = 0; i < 4; i++) from[i] = ip[12 + i];
            return WAIT_REPLY;
        }

        if (ic[0] == 3) {                                        /* destination unreachable */
            unsigned char *o = ic + 8;                           /* quoted original packet */
            if ((unsigned int)(o - rxf) + 20 > (unsigned int)n) continue;
            unsigned int ohl = (unsigned int)(o[0] & 0x0F) * 4;
            if (ohl < 20 || (unsigned int)(o - rxf) + ohl + 8 > (unsigned int)n) continue;
            if (o[9] != 1) continue;
            unsigned char *oc = o + ohl;
            unsigned int id = ((unsigned int)oc[4] << 8) | oc[5];
            unsigned int sq = ((unsigned int)oc[6] << 8) | oc[7];
            if (id != ICMP_ID || sq != seq) continue;
            for (int i = 0; i < 4; i++) from[i] = ip[12 + i];
            return WAIT_UNREACH;
        }
    }
    return WAIT_TIMEOUT;
}

/* ---------- UDP + DNS ---------- */

static unsigned short next_port = 49152;
static unsigned short dns_counter = 1;

static unsigned short udp_checksum(const unsigned char *src, const unsigned char *dst,
                                   const unsigned char *udp, unsigned int len) {
    unsigned int sum = 0;
    for (int i = 0; i < 4; i += 2) {
        sum += ((unsigned int)src[i] << 8) | src[i + 1];
        sum += ((unsigned int)dst[i] << 8) | dst[i + 1];
    }
    sum += 17;                                          /* protocol UDP */
    sum += len;
    unsigned int i = 0;
    for (; i + 1 < len; i += 2) sum += ((unsigned int)udp[i] << 8) | udp[i + 1];
    if (len & 1) sum += (unsigned int)udp[len - 1] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    unsigned short c = (unsigned short)~sum;
    return c ? c : 0xFFFF;
}

static int send_udp(const unsigned char *src_ip, const unsigned char *dst_ip,
                    const unsigned char *dst_mac,
                    unsigned short sport, unsigned short dport,
                    const unsigned char *data, unsigned int dlen) {
    static unsigned char dgram[8 + 320];
    unsigned int ulen = 8 + dlen;

    if (ulen > sizeof(dgram)) return -1;
    dgram[0] = (unsigned char)(sport >> 8);
    dgram[1] = (unsigned char)(sport & 0xFF);
    dgram[2] = (unsigned char)(dport >> 8);
    dgram[3] = (unsigned char)(dport & 0xFF);
    dgram[4] = (unsigned char)(ulen >> 8);
    dgram[5] = (unsigned char)(ulen & 0xFF);
    dgram[6] = 0; dgram[7] = 0;
    for (unsigned int i = 0; i < dlen; i++) dgram[8 + i] = data[i];

    unsigned short c = udp_checksum(src_ip, dst_ip, dgram, ulen);
    dgram[6] = (unsigned char)(c >> 8);
    dgram[7] = (unsigned char)(c & 0xFF);

    return send_ip_packet(src_ip, dst_ip, dst_mac, 17, dgram, ulen);
}

/* A host name: letters, digits, '-' and '.', labels of 1..63 characters,
   and a label may not start or end with '-'. */
static int name_valid(const char *s) {
    int len = 0, label = 0;
    char prev = 0;
    for (int i = 0; s[i] != '\0'; i++) {
        char c = s[i];
        len++;
        if (len > 253) return 0;
        if (c == '.') {
            if (label == 0 || prev == '-') return 0;    /* empty label or ends with '-' */
            label = 0;
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '-') {
            if (c == '-' && label == 0) return 0;       /* starts with '-' */
            label++;
            if (label > 63) return 0;
        } else {
            return 0;
        }
        prev = c;
    }
    return (len > 0 && label > 0 && prev != '-');       /* no trailing dot */
}

/* Builds a DNS query for an A record. Returns the length, or -1. */
static int dns_build_query(const char *name, unsigned short id, unsigned char *out) {
    int pos = 12;

    out[0] = (unsigned char)(id >> 8);
    out[1] = (unsigned char)(id & 0xFF);
    out[2] = 0x01; out[3] = 0x00;                   /* standard query, recursion desired */
    out[4] = 0x00; out[5] = 0x01;                   /* 1 question */
    for (int i = 6; i < 12; i++) out[i] = 0;

    const char *p = name;
    while (*p) {
        int l = 0;
        while (p[l] != '\0' && p[l] != '.') l++;
        if (l == 0 || l > 63) return -1;
        out[pos++] = (unsigned char)l;
        for (int k = 0; k < l; k++) out[pos++] = (unsigned char)p[k];
        p += l;
        if (*p == '.') p++;
    }
    out[pos++] = 0;                                 /* end of name */
    out[pos++] = 0x00; out[pos++] = 0x01;           /* type A */
    out[pos++] = 0x00; out[pos++] = 0x01;           /* class IN */
    return pos;
}

/* Skips a (possibly compressed) name. Returns the offset after it, or -1. */
static int dns_skip_name(const unsigned char *m, int len, int off) {
    for (;;) {
        if (off >= len) return -1;
        unsigned char b = m[off];
        if (b == 0) return off + 1;
        if ((b & 0xC0) == 0xC0) return (off + 2 <= len) ? off + 2 : -1;
        if (b & 0xC0) return -1;
        off += b + 1;
    }
}

#define DNS_OK            0
#define DNS_ERR_NONET    -1
#define DNS_ERR_TIMEOUT  -2
#define DNS_ERR_NXDOMAIN -3
#define DNS_ERR_FAIL     -4
#define DNS_ERR_NAME     -5
#define DNS_ERR_NOADDR   -6
#define DNS_ERR_NODNS    -7
#define DNS_ERR_NOGW     -8
#define DNS_IGNORE        1

static int dns_parse(const unsigned char *m, int len, unsigned short id, unsigned char *ip_out) {
    if (len < 12) return DNS_IGNORE;
    if ((unsigned short)((m[0] << 8) | m[1]) != id) return DNS_IGNORE;
    if (!(m[2] & 0x80)) return DNS_IGNORE;                 /* not a response */

    int rcode = m[3] & 0x0F;
    if (rcode == 3) return DNS_ERR_NXDOMAIN;
    if (rcode != 0) return DNS_ERR_FAIL;

    int qd = (m[4] << 8) | m[5];
    int an = (m[6] << 8) | m[7];
    int off = 12;

    for (int i = 0; i < qd; i++) {
        off = dns_skip_name(m, len, off);
        if (off < 0 || off + 4 > len) return DNS_ERR_FAIL;
        off += 4;
    }

    for (int i = 0; i < an; i++) {
        off = dns_skip_name(m, len, off);
        if (off < 0 || off + 10 > len) return DNS_ERR_FAIL;
        int type  = (m[off] << 8) | m[off + 1];
        int cls   = (m[off + 2] << 8) | m[off + 3];
        int rdlen = (m[off + 8] << 8) | m[off + 9];
        off += 10;
        if (off + rdlen > len) return DNS_ERR_FAIL;

        if (type == 1 && cls == 1 && rdlen == 4) {          /* A record */
            for (int k = 0; k < 4; k++) ip_out[k] = m[off + k];
            return DNS_OK;
        }
        off += rdlen;                                       /* CNAME etc.: skip */
    }
    return DNS_ERR_NOADDR;
}

static int dns_wait(unsigned short id, unsigned short sport, unsigned char *ip_out) {
    unsigned int t0 = timer_ticks();

    while (timer_ticks() - t0 < MS(DNS_WAIT_MS)) {
        int n = rtl8139_poll(rxf, sizeof(rxf));
        if (n <= 0) continue;

        if (n >= 14 && rxf[12] == 0x08 && rxf[13] == 0x06) {
            handle_arp(rxf, n);
            continue;
        }
        if (n < 14 + 20 + 8) continue;
        if (!(rxf[12] == 0x08 && rxf[13] == 0x00)) continue;

        unsigned char *ip = rxf + 14;
        if ((ip[0] >> 4) != 4) continue;
        unsigned int ihl = (unsigned int)(ip[0] & 0x0F) * 4;
        if (ihl < 20 || 14 + ihl + 8 > (unsigned int)n) continue;
        if (ip[9] != 17) continue;                               /* not UDP */
        if (!ip_eq(ip + 16, my_ip) || !ip_eq(ip + 12, dns_ip)) continue;

        unsigned char *u = ip + ihl;
        unsigned int usport = ((unsigned int)u[0] << 8) | u[1];
        unsigned int udport = ((unsigned int)u[2] << 8) | u[3];
        unsigned int ulen   = ((unsigned int)u[4] << 8) | u[5];
        if (usport != DNS_PORT || udport != sport) continue;
        if (ulen < 8 || 14 + ihl + ulen > (unsigned int)n) continue;

        int r = dns_parse(u + 8, (int)(ulen - 8), id, ip_out);
        if (r != DNS_IGNORE) return r;
    }
    return DNS_ERR_TIMEOUT;
}

/* Looks up the IPv4 address of a host name through the DNS server (UDP port 53).
   Returns DNS_OK or one of the DNS_ERR_* codes. */
static int dns_lookup(const char *name, unsigned char ip[4]) {
    unsigned char dns_mac[6];
    unsigned char query[300];

    if (!name_valid(name)) return DNS_ERR_NAME;
    if (ip_is_zero(dns_ip)) return DNS_ERR_NODNS;

    /* a DNS server outside our subnet is reached through the gateway */
    const unsigned char *dns_hop = on_link(dns_ip) ? dns_ip : gw_ip;
    if (dns_hop == gw_ip && ip_is_zero(gw_ip)) return DNS_ERR_NOGW;

    rtl8139_get_mac(my_mac);
    if (arp_resolve(dns_hop, dns_mac) != 0) return DNS_ERR_NONET;

    unsigned short id = (unsigned short)(timer_ticks() ^ (dns_counter * 0x9E37u));
    dns_counter++;
    unsigned short sport = next_port++;
    if (next_port < 49152) next_port = 49152;

    int qlen = dns_build_query(name, id, query);
    if (qlen < 0) return DNS_ERR_NAME;

    for (int attempt = 0; attempt < DNS_TRIES; attempt++) {
        if (send_udp(my_ip, dns_ip, dns_mac, sport, DNS_PORT, query, (unsigned int)qlen) != 0) {
            return DNS_ERR_NONET;
        }
        int r = dns_wait(id, sport, ip);
        if (r != DNS_ERR_TIMEOUT) return r;
    }
    return DNS_ERR_TIMEOUT;
}

/* ---------- DHCP ---------- */

struct dhcp_msg {
    unsigned char type;                 /* 2 = offer, 5 = ack, 6 = nak */
    unsigned char yiaddr[4];
    unsigned char mask[4];
    unsigned char router[4];
    unsigned char dns[4];
    unsigned char server[4];
    unsigned int  lease;
    unsigned char has_mask, has_router, has_dns, has_lease;
};

static unsigned int dhcp_xid = 0;

static void arp_cache_clear(void) {
    for (int i = 0; i < ARP_CACHE_SIZE; i++) arp_used[i] = 0;
    arp_next = 0;
}

/* msg_type 1 = DISCOVER, 3 = REQUEST. Sent as a broadcast from 0.0.0.0. */
static int dhcp_send(unsigned char msg_type, const unsigned char *req_ip, const unsigned char *server_id) {
    static unsigned char p[300];
    static const unsigned char zero_ip[4]   = {0, 0, 0, 0};
    static const unsigned char bcast_ip[4]  = {255, 255, 255, 255};
    static const unsigned char bcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const char host[7] = {'s', 'i', 'm', 'o', 'r', 'g', 'h'};

    for (unsigned int i = 0; i < sizeof(p); i++) p[i] = 0;

    p[0] = 1;                                           /* BOOTREQUEST */
    p[1] = 1;                                           /* Ethernet */
    p[2] = 6;                                           /* hardware address length */
    p[4] = (unsigned char)(dhcp_xid >> 24);
    p[5] = (unsigned char)(dhcp_xid >> 16);
    p[6] = (unsigned char)(dhcp_xid >> 8);
    p[7] = (unsigned char)(dhcp_xid);
    p[10] = 0x80;                                       /* ask for a broadcast reply */
    for (int i = 0; i < 6; i++) p[28 + i] = my_mac[i];  /* client hardware address */

    p[236] = 0x63; p[237] = 0x82; p[238] = 0x53; p[239] = 0x63;   /* magic cookie */

    unsigned int o = 240;
    p[o++] = 53; p[o++] = 1; p[o++] = msg_type;
    p[o++] = 61; p[o++] = 7; p[o++] = 1;                /* client identifier */
    for (int i = 0; i < 6; i++) p[o++] = my_mac[i];
    if (req_ip) {
        p[o++] = 50; p[o++] = 4;                        /* requested IP address */
        for (int i = 0; i < 4; i++) p[o++] = req_ip[i];
    }
    if (server_id) {
        p[o++] = 54; p[o++] = 4;                        /* server identifier */
        for (int i = 0; i < 4; i++) p[o++] = server_id[i];
    }
    p[o++] = 12; p[o++] = 7;                            /* host name */
    for (int i = 0; i < 7; i++) p[o++] = (unsigned char)host[i];
    p[o++] = 55; p[o++] = 4;                            /* parameters we want */
    p[o++] = 1; p[o++] = 3; p[o++] = 6; p[o++] = 51;    /* mask, router, DNS, lease */
    p[o++] = 255;                                       /* end */

    return send_udp(zero_ip, bcast_ip, bcast_mac, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, p, sizeof(p));
}

/* Waits for a DHCP reply to our transaction. Returns the message type, or 0 on timeout. */
static int dhcp_wait(unsigned int timeout_ms, struct dhcp_msg *m) {
    unsigned int t0 = timer_ticks();

    while (timer_ticks() - t0 < MS(timeout_ms)) {
        int n = rtl8139_poll(rxf, sizeof(rxf));
        if (n <= 0) continue;

        if (n < 14 + 20 + 8 + 240) continue;
        if (!(rxf[12] == 0x08 && rxf[13] == 0x00)) continue;

        unsigned char *ip = rxf + 14;
        if ((ip[0] >> 4) != 4) continue;
        unsigned int ihl = (unsigned int)(ip[0] & 0x0F) * 4;
        if (ihl < 20 || 14 + ihl + 8 > (unsigned int)n) continue;
        if (ip[9] != 17) continue;                               /* not UDP */

        unsigned char *u = ip + ihl;
        unsigned int usport = ((unsigned int)u[0] << 8) | u[1];
        unsigned int udport = ((unsigned int)u[2] << 8) | u[3];
        unsigned int ulen   = ((unsigned int)u[4] << 8) | u[5];
        if (usport != DHCP_SERVER_PORT || udport != DHCP_CLIENT_PORT) continue;
        if (ulen < 8 + 240 || 14 + ihl + ulen > (unsigned int)n) continue;

        const unsigned char *p = u + 8;
        unsigned int plen = ulen - 8;

        if (p[0] != 2) continue;                                 /* not a BOOTREPLY */
        unsigned int xid = ((unsigned int)p[4] << 24) | ((unsigned int)p[5] << 16) |
                           ((unsigned int)p[6] << 8) | p[7];
        if (xid != dhcp_xid) continue;                           /* not our transaction */
        int mine = 1;
        for (int i = 0; i < 6; i++) if (p[28 + i] != my_mac[i]) mine = 0;
        if (!mine) continue;
        if (!(p[236] == 0x63 && p[237] == 0x82 && p[238] == 0x53 && p[239] == 0x63)) continue;

        unsigned char *raw = (unsigned char *)m;
        for (unsigned int i = 0; i < sizeof(*m); i++) raw[i] = 0;
        ip_copy(m->yiaddr, p + 16);
        ip_copy(m->server, ip + 12);                             /* default: who sent it */

        unsigned int o = 240;
        while (o < plen) {
            unsigned char code = p[o++];
            if (code == 0) continue;                             /* padding */
            if (code == 255) break;                              /* end */
            if (o >= plen) break;
            unsigned int l = p[o++];
            if (o + l > plen) break;

            if (code == 53 && l >= 1) m->type = p[o];
            else if (code == 1 && l >= 4)  { ip_copy(m->mask, p + o);   m->has_mask = 1; }
            else if (code == 3 && l >= 4)  { ip_copy(m->router, p + o); m->has_router = 1; }
            else if (code == 6 && l >= 4)  { ip_copy(m->dns, p + o);    m->has_dns = 1; }
            else if (code == 54 && l >= 4) { ip_copy(m->server, p + o); }
            else if (code == 51 && l >= 4) {
                m->lease = ((unsigned int)p[o] << 24) | ((unsigned int)p[o + 1] << 16) |
                           ((unsigned int)p[o + 2] << 8) | p[o + 3];
                m->has_lease = 1;
            }
            o += l;
        }

        if (m->type != 0) return m->type;
    }
    return 0;
}

/* Asks the network for an address: DISCOVER -> OFFER -> REQUEST -> ACK.
   Returns 0 on success (settings applied), -1 if nobody answered
   (the old settings are kept). */
static int dhcp_acquire(int tries, unsigned int wait_ms) {
    static const unsigned char zero[4] = {0, 0, 0, 0};
    static const unsigned char default_mask[4] = {255, 255, 255, 0};
    unsigned char old_ip[4], old_mask[4], old_gw[4], old_dns[4];
    struct dhcp_msg offer, ack;

    rtl8139_get_mac(my_mac);

    ip_copy(old_ip, my_ip);
    ip_copy(old_mask, netmask);
    ip_copy(old_gw, gw_ip);
    ip_copy(old_dns, dns_ip);

    ip_copy(my_ip, zero);                       /* we have no address while asking */
    dhcp_xid = timer_ticks() ^ 0x53494D52u;

    for (int attempt = 0; attempt < tries; attempt++) {
        if (dhcp_send(1, 0, 0) != 0) break;
        if (dhcp_wait(wait_ms, &offer) != 2) continue;           /* no OFFER */

        if (dhcp_send(3, offer.yiaddr, offer.server) != 0) break;
        int t = dhcp_wait(wait_ms, &ack);

        if (t == 5 && !ip_is_zero(ack.yiaddr)) {                 /* ACK: we own the address */
            ip_copy(my_ip, ack.yiaddr);
            ip_copy(netmask, ack.has_mask ? ack.mask : default_mask);
            ip_copy(gw_ip, ack.has_router ? ack.router : zero);
            ip_copy(dns_ip, ack.has_dns ? ack.dns : zero);
            ip_copy(dhcp_server, ack.server);
            dhcp_lease = ack.has_lease ? ack.lease : 0;
            dhcp_ok = 1;

            arp_cache_clear();
            send_arp(1, my_ip, 0);                               /* announce ourselves */
            return 0;
        }
        dhcp_xid++;                                              /* NAK or silence: start over */
    }

    ip_copy(my_ip, old_ip);
    ip_copy(netmask, old_mask);
    ip_copy(gw_ip, old_gw);
    ip_copy(dns_ip, old_dns);
    return -1;
}

static void print_mac(const unsigned char *m) {
    for (int i = 0; i < 6; i++) {
        if (i) print(":");
        print_hex(m[i], 2);
    }
}

static void print_config(void) {
    unsigned char mac[6];
    rtl8139_get_mac(mac);

    print("IP address : "); print_ip(my_ip);  print("\n");
    print("Subnet mask: "); print_ip(netmask); print("\n");
    print("Gateway    : ");
    if (ip_is_zero(gw_ip)) print("(none)"); else print_ip(gw_ip);
    print("\n");
    print("DNS server : ");
    if (ip_is_zero(dns_ip)) print("(none)"); else print_ip(dns_ip);
    print("\n");
    print("MAC address: "); print_mac(mac); print("\n");

    if (dhcp_ok) {
        print("Source     : DHCP (server "); print_ip(dhcp_server); print(")\n");
        if (dhcp_lease == 0xFFFFFFFFu) {
            print("Lease      : infinite\n");
        } else if (dhcp_lease != 0) {
            print("Lease      : "); print_dec(dhcp_lease); print(" seconds\n");
        }
    } else {
        print("Source     : default settings (DHCP was not used)\n");
    }
}

/* Called once at boot, after the network card is ready. */
void net_init(void) {
    if (!rtl8139_present()) return;
    if (!rtl8139_link_up()) {
        print("Network: cable is unplugged\n");
        return;
    }

    print("DHCP: asking the network for an address...\n");
    if (dhcp_acquire(2, 2000) == 0) {
        print("DHCP: got ");
        print_ip(my_ip);
        print(" (gateway ");
        if (ip_is_zero(gw_ip)) print("none"); else print_ip(gw_ip);
        print(", DNS ");
        if (ip_is_zero(dns_ip)) print("none"); else print_ip(dns_ip);
        print(")\n");
    } else {
        print("DHCP: no answer. Using default settings: ");
        print_ip(my_ip);
        print("\n");
    }
}

/* ---------- ping ---------- */

/* Checks that a card exists and the cable is connected; prints an error if not. */
static int net_ready(void) {
    if (!rtl8139_present()) {
        print("Error: no network card found.\n");
        print("Start the OS with 'make run'.\n");
        return 0;
    }
    if (!rtl8139_link_up()) {
        print("Error: network cable is unplugged (link is down).\n");
        return 0;
    }
    return 1;
}

static void net_ping_named(const char *name, const unsigned char ip[4]) {
    unsigned char hop_mac[6];
    const unsigned char *hop;

    if (!net_ready()) return;
    if (ip_eq(ip, my_ip) || ip[0] == 127) {
        print("This is the address of this computer itself.\n");
        return;
    }

    rtl8139_get_mac(my_mac);
    hop = on_link(ip) ? ip : gw_ip;

    if (hop == gw_ip && ip_is_zero(gw_ip)) {
        print("Error: no gateway is configured.\n");
        print("Run 'get dhcp' to get network settings.\n");
        return;
    }

    if (arp_resolve(hop, hop_mac) != 0) {
        if (hop == gw_ip) {
            print("Error: no network connection.\n");
            print("Cannot reach the gateway (");
            print_ip(gw_ip);
            print(").\n");
        } else {
            print("Error: host ");
            print_ip(ip);
            print(" is not reachable on the local network.\n");
        }
        return;
    }

    print("Pinging ");
    if (name) {
        print(name);
        print(" [");
        print_ip(ip);
        print("]");
    } else {
        print_ip(ip);
    }
    print(" with ");
    print_dec(PING_PAYLOAD);
    print(" bytes of data:\n");

    unsigned int received = 0;
    unsigned int unreach = 0;
    unsigned int min_us = 0xFFFFFFFFu, max_us = 0, sum_us = 0;

    for (unsigned int seq = 1; seq <= PING_COUNT; seq++) {
        unsigned int rtt = 0, ttl = 0, bytes = 0;
        unsigned char from[4];

        if (send_echo(ip, hop_mac, (unsigned short)seq) != 0) {
            print("Error: could not send the packet.\n");
            return;
        }
        unsigned int t_send = timer_ticks();

        int r = wait_echo((unsigned short)seq, ip, t_send, &rtt, &ttl, &bytes, from);

        if (r == WAIT_REPLY) {
            received++;
            sum_us += rtt;
            if (rtt < min_us) min_us = rtt;
            if (rtt > max_us) max_us = rtt;
            print("Reply from ");
            print_ip(from);
            print(": bytes=");
            print_dec(bytes);
            print(" time=");
            print_ms(rtt);
            print(" TTL=");
            print_dec(ttl);
            print("\n");
        } else if (r == WAIT_UNREACH) {
            unreach++;
            print("Reply from ");
            print_ip(from);
            print(": destination unreachable\n");
        } else {
            print("Request timed out.\n");
        }

        /* wait ~1 second between pings (but not after the last one) */
        if (seq < PING_COUNT) {
            unsigned int t0 = timer_ticks();
            if (r == WAIT_REPLY) {
                while (timer_ticks() - t0 < MS(1000)) {
                    int n = rtl8139_poll(rxf, sizeof(rxf));
                    if (n >= 14 && rxf[12] == 0x08 && rxf[13] == 0x06) handle_arp(rxf, n);
                }
            }
        }
    }

    print("\n--- ");
    if (name) print(name); else print_ip(ip);
    print(" ping statistics ---\n");
    print_dec(PING_COUNT);
    print(" sent, ");
    print_dec(received);
    print(" received, ");
    print_dec(((PING_COUNT - received) * 100) / PING_COUNT);
    print("% lost\n");

    if (received > 0) {
        print("time min/avg/max = ");
        print_ms(min_us);
        print(" / ");
        print_ms(sum_us / received);
        print(" / ");
        print_ms(max_us);
        print("\n");
    } else if (unreach > 0) {
        print("Error: the destination is unreachable.\n");
    } else if (hop == gw_ip && !ip_eq(ip, gw_ip)) {
        print("Error: no internet access.\n");
        print("The network card is connected, but no reply came from ");
        print_ip(ip);
        print(".\n");
    } else {
        print("Error: the host did not answer.\n");
    }
}

void net_ping(const unsigned char ip[4]) {
    net_ping_named(0, ip);
}

/* ---------- parsing / shell command ---------- */

int net_parse_ip(const char *s, unsigned char ip[4]) {
    int part = 0;
    unsigned int val = 0;
    int digits = 0;

    for (int i = 0; ; i++) {
        char c = s[i];
        if (c >= '0' && c <= '9') {
            val = val * 10 + (unsigned int)(c - '0');
            digits++;
            if (digits > 3 || val > 255) return -1;
        } else if (c == '.' || c == '\0') {
            if (digits == 0) return -1;
            if (part > 3) return -1;
            ip[part++] = (unsigned char)val;
            val = 0;
            digits = 0;
            if (c == '\0') break;
        } else {
            return -1;
        }
    }
    return (part == 4) ? 0 : -1;
}

static void get_usage(void) {
    print("Usage: get ping <ip address or website>\n");
    print("       get ip <website>\n");
    print("       get dhcp      (get an IP address from the network)\n");
    print("       get config    (show the current network settings)\n");
    print("Example: get ping 10.0.2.2\n");
    print("         get ping google.com\n");
}

static void print_dns_error(int code, const char *name) {
    switch (code) {
    case DNS_ERR_NONET:
        print("Error: no network connection.\n");
        print("Cannot reach the DNS server (");
        print_ip(dns_ip);
        print(").\n");
        break;
    case DNS_ERR_TIMEOUT:
        print("Error: the DNS server did not answer.\n");
        print("You may have no internet access.\n");
        break;
    case DNS_ERR_NXDOMAIN:
        print("Error: cannot find '");
        print(name);
        print("'. This name does not exist.\n");
        break;
    case DNS_ERR_NOADDR:
        print("Error: no IPv4 address found for '");
        print(name);
        print("'.\n");
        break;
    case DNS_ERR_NAME:
        print("Error: invalid website name.\n");
        break;
    case DNS_ERR_NODNS:
        print("Error: no DNS server is configured.\n");
        print("Run 'get dhcp' to get network settings.\n");
        break;
    case DNS_ERR_NOGW:
        print("Error: no gateway is configured.\n");
        print("Run 'get dhcp' to get network settings.\n");
        break;
    default:
        print("Error: the DNS lookup failed.\n");
        print("You may have no internet access.\n");
        break;
    }
}

int net_resolve(const char *name, unsigned char ip[4]) {
    return dns_lookup(name, ip);
}

static int streq(const char *a, const char *b) {
    int i = 0;
    while (a[i] != '\0' && a[i] == b[i]) i++;
    return a[i] == b[i];
}

/* only digits and dots: the user meant an IP address, not a name */
static int looks_like_ip(const char *s) {
    for (int i = 0; s[i] != '\0'; i++) {
        if (!((s[i] >= '0' && s[i] <= '9') || s[i] == '.')) return 0;
    }
    return s[0] != '\0';
}

/* Takes exactly one argument from s. 0 ok, -1 missing, -2 too long, -3 extra text. */
static int take_arg(const char *s, char *buf, int cap) {
    while (*s == ' ') s++;
    if (*s == '\0') return -1;

    int n = 0;
    while (s[n] != '\0' && s[n] != ' ') {
        if (n >= cap - 1) return -2;
        buf[n] = s[n];
        n++;
    }
    buf[n] = '\0';

    const char *e = s + n;
    while (*e == ' ') e++;
    return (*e != '\0') ? -3 : 0;
}

/* Turns the user's text (IP or website) into an IP. Returns 0 on success.
   *named = 1 if it was a website name that was resolved through DNS. */
static int resolve_target(const char *arg, unsigned char ip[4], int *named) {
    *named = 0;

    if (net_parse_ip(arg, ip) == 0) return 0;

    if (looks_like_ip(arg)) {
        print("Error: invalid IP address.\n");
        get_usage();
        return -1;
    }

    if (streq(arg, "localhost")) {
        ip[0] = 127; ip[1] = 0; ip[2] = 0; ip[3] = 1;
        return 0;
    }

    if (!name_valid(arg)) {
        print_dns_error(DNS_ERR_NAME, arg);
        return -1;
    }
    if (!net_ready()) return -1;

    print("Resolving ");
    print(arg);
    print(" ... ");

    int r = dns_lookup(arg, ip);
    if (r != DNS_OK) {
        print("failed\n");
        print_dns_error(r, arg);
        return -1;
    }
    print_ip(ip);
    print("\n");
    *named = 1;
    return 0;
}

void net_cmd_get(const char *args) {
    char buf[256];
    unsigned char ip[4];
    int named;

    while (*args == ' ') args++;

    if (*args == '\0') {
        get_usage();
        return;
    }

    int is_ping = (args[0] == 'p' && args[1] == 'i' && args[2] == 'n' && args[3] == 'g' &&
                   (args[4] == ' ' || args[4] == '\0'));
    int is_ip   = (args[0] == 'i' && args[1] == 'p' && (args[2] == ' ' || args[2] == '\0'));
    int is_dhcp = (args[0] == 'd' && args[1] == 'h' && args[2] == 'c' && args[3] == 'p' &&
                   (args[4] == ' ' || args[4] == '\0'));
    int is_conf = (args[0] == 'c' && args[1] == 'o' && args[2] == 'n' && args[3] == 'f' &&
                   args[4] == 'i' && args[5] == 'g' && (args[6] == ' ' || args[6] == '\0'));

    if (is_dhcp || is_conf) {
        if (take_arg(args + (is_dhcp ? 4 : 6), buf, sizeof(buf)) != -1) {   /* these take no argument */
            get_usage();
            return;
        }
        if (!rtl8139_present()) {
            print("Error: no network card found.\n");
            print("Start the OS with 'make run'.\n");
            return;
        }
        if (is_conf) {
            print_config();
            return;
        }
        if (!net_ready()) return;

        print("Asking the network for an address (DHCP) ...\n");
        if (dhcp_acquire(4, 3000) == 0) {
            print("Success. Your new settings:\n");
            print_config();
        } else {
            print("Error: no DHCP server answered.\n");
            print("Check that the network is connected and has a DHCP server.\n");
            print("The old settings are kept.\n");
        }
        return;
    }

    if (!is_ping && !is_ip) {
        print("Error: unknown option for 'get'.\n");
        get_usage();
        return;
    }

    int r = take_arg(args + (is_ping ? 4 : 2), buf, sizeof(buf));
    if (r == -2) {
        print("Error: the address is too long.\n");
        return;
    }
    if (r != 0) {
        get_usage();
        return;
    }

    if (is_ip) {
        if (net_parse_ip(buf, ip) == 0) {
            print("That is already an IP address.\n");
            return;
        }
        resolve_target(buf, ip, &named);
        return;
    }

    if (resolve_target(buf, ip, &named) != 0) return;
    net_ping_named(named ? buf : 0, ip);
}
