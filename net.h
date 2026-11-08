#ifndef NET_H
#define NET_H

/* Parses "a.b.c.d". Returns 0 on success, -1 if the text is not a valid IPv4 address. */
int  net_parse_ip(const char *s, unsigned char ip[4]);

/* Looks up the IPv4 address of a website name (DNS over UDP port 53). 0 = ok. */
int  net_resolve(const char *name, unsigned char ip[4]);

/* Sends 4 ICMP echo requests (ping) and prints the results. */
void net_ping(const unsigned char ip[4]);

/* Gets an IP address from the network (DHCP). Call once at boot, after rtl8139_init(). */
void net_init(void);

/* Handles the shell command "get ...". args = text after the word "get". */
void net_cmd_get(const char *args);

#endif
