#ifndef RTL8139_H
#define RTL8139_H

int  rtl8139_init(void);                       /* 0 = card ready, -1 = no card / failed */
int  rtl8139_present(void);
int  rtl8139_link_up(void);
void rtl8139_get_mac(unsigned char mac[6]);
int  rtl8139_send(const unsigned char *frame, unsigned int len);   /* 0 = ok */
int  rtl8139_poll(unsigned char *buf, unsigned int cap);           /* frame length, 0 = nothing */
void rtl8139_print_info(void);
void rtl8139_arp_test(void);

#endif
