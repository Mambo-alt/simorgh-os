#ifndef SHA256_H
#define SHA256_H

typedef struct {
    unsigned int  h[8];
    unsigned char buf[64];
    unsigned int  buf_len;
    unsigned int  total;        /* bytes hashed so far */
} sha256_ctx;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *data, unsigned int len);
void sha256_final(sha256_ctx *c, unsigned char out[32]);
void sha256(const void *data, unsigned int len, unsigned char out[32]);

#endif
