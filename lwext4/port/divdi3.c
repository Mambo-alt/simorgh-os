/* 64-bit division helpers: the compiler calls these on 32-bit x86 for "/" and "%" on 64-bit values.
   Plain shift-and-subtract: slow, but correct and tiny. */
typedef unsigned long long u64;
typedef long long          s64;

static u64 udivmod(u64 n, u64 d, u64 *rem) {
    u64 q = 0, r = 0;
    if (d == 0) { if (rem) *rem = 0; return 0; }
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= (u64)1 << i; }
    }
    if (rem) *rem = r;
    return q;
}

u64 __udivdi3(u64 n, u64 d) { return udivmod(n, d, 0); }
u64 __umoddi3(u64 n, u64 d) { u64 r; udivmod(n, d, &r); return r; }

s64 __divdi3(s64 n, s64 d) {
    int neg = (n < 0) ^ (d < 0);
    u64 q = udivmod(n < 0 ? (u64)-n : (u64)n, d < 0 ? (u64)-d : (u64)d, 0);
    return neg ? -(s64)q : (s64)q;
}

s64 __moddi3(s64 n, s64 d) {
    u64 r;
    udivmod(n < 0 ? (u64)-n : (u64)n, d < 0 ? (u64)-d : (u64)d, &r);
    return n < 0 ? -(s64)r : (s64)r;
}

/* newer gcc versions call this one directly: quotient returned, remainder stored in *rem */
u64 __udivmoddi4(u64 n, u64 d, u64 *rem) { return udivmod(n, d, rem); }
