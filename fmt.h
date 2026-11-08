#ifndef FMT_H
#define FMT_H

/* print v as hex using exactly `digits` digits (1..8), no "0x" prefix */
void print_hex(unsigned int v, int digits);

/* print v as an unsigned decimal number */
void print_dec(unsigned int v);

#endif
