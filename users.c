#include "users.h"
#include "sha256.h"
#include "disk.h"
#include "timer.h"
#include "screen.h"
#include "fmt.h"

/* Reserved area on the disk image, outside the SimorghFS area (which ends near LBA 2400). */
#define USERS_LBA          4000
#define USERS_COPY_SECTORS 2
#define USERS_COPIES       2
#define USERS_MAGIC        0x53554D53u    /* "SMUS" */
#define USERS_VERSION      1
#define HASH_ROUNDS        4096
#define FIRST_UID          1000

#define FLAG_HAS_PASSWORD  1u
#define FLAG_SUDO          2u       /* may use sudo */

struct user {
    char          name[USER_NAME_MAX];     /* not NUL-terminated if exactly 16 long */
    unsigned int  uid;
    unsigned int  flags;
    unsigned char salt[16];
    unsigned char hash[32];
};                                         /* 72 bytes */

#define HEADER_BYTES 20
#define DISK_BYTES   (USERS_COPY_SECTORS * 512)

_Static_assert(HEADER_BYTES + USER_MAX * sizeof(struct user) <= DISK_BYTES,
               "user table does not fit in the reserved sectors");

static struct user table[USER_MAX];
static int         count = 0;
static unsigned int generation = 0;
static int         active_copy = 1;        /* copy that holds the newest valid data */

/* ---------- helpers ---------- */

static int str_len(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static int str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

static void wipe(void *p, unsigned int n) {
    volatile unsigned char *q = (volatile unsigned char *)p;
    for (unsigned int i = 0; i < n; i++) q[i] = 0;
}

static unsigned int rd32(const unsigned char *q) {
    return (unsigned int)q[0] | ((unsigned int)q[1] << 8) |
           ((unsigned int)q[2] << 16) | ((unsigned int)q[3] << 24);
}

static void wr32(unsigned char *q, unsigned int v) {
    q[0] = (unsigned char)v;
    q[1] = (unsigned char)(v >> 8);
    q[2] = (unsigned char)(v >> 16);
    q[3] = (unsigned char)(v >> 24);
}

static unsigned int crc32(const unsigned char *d, unsigned int n) {
    unsigned int crc = 0xFFFFFFFFu;
    for (unsigned int i = 0; i < n; i++) {
        crc ^= d[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static unsigned int rdtsc32(void) {
    unsigned int lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return lo ^ hi;
}

/* the name as a NUL-terminated string (names fill all 16 bytes when 16 long) */
static void entry_name(const struct user *u, char out[USER_NAME_MAX + 1]) {
    int i = 0;
    while (i < USER_NAME_MAX && u->name[i]) { out[i] = u->name[i]; i++; }
    out[i] = '\0';
}

static int find(const char *name) {
    char tmp[USER_NAME_MAX + 1];
    for (int i = 0; i < count; i++) {
        entry_name(&table[i], tmp);
        if (str_eq(tmp, name)) return i;
    }
    return -1;
}

static int name_valid(const char *name) {
    int n = str_len(name);
    if (n < 1 || n > USER_NAME_MAX) return 0;
    char c = name[0];
    if (!((c >= 'a' && c <= 'z') || c == '_')) return 0;
    for (int i = 1; i < n; i++) {
        c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    }
    return 1;
}

/* ---------- password hashing ---------- */

/* salted, iterated SHA-256: h = H(salt|pw), then h = H(h|salt|pw) many times */
static void derive(const unsigned char salt[16], const char *pw, unsigned char out[32]) {
    unsigned char buf[32 + 16 + PW_MAX];
    int n = str_len(pw);
    if (n > PW_MAX) n = PW_MAX;

    for (int i = 0; i < 16; i++) buf[i] = salt[i];
    for (int i = 0; i < n; i++) buf[16 + i] = (unsigned char)pw[i];
    sha256(buf, 16 + n, out);

    for (int r = 0; r < HASH_ROUNDS; r++) {
        for (int i = 0; i < 32; i++) buf[i] = out[i];
        for (int i = 0; i < 16; i++) buf[32 + i] = salt[i];
        for (int i = 0; i < n; i++) buf[48 + i] = (unsigned char)pw[i];
        sha256(buf, 48 + n, out);
    }
    wipe(buf, sizeof(buf));
}

/* Not a real random number generator: it mixes the CPU cycle counter and the PIT
   (both depend on exactly when the person typed). Good enough to make every salt
   different; real entropy gathering comes later. */
static void make_salt(unsigned char salt[16], const char *name) {
    static unsigned int counter = 0;
    unsigned char seed[48];
    unsigned int a = rdtsc32(), b = timer_ticks(), c = ++counter;
    wr32(seed, a);
    wr32(seed + 4, b);
    wr32(seed + 8, c);
    int n = str_len(name);
    if (n > 24) n = 24;
    for (int i = 0; i < n; i++) seed[12 + i] = (unsigned char)name[i];
    wr32(seed + 12 + n, rdtsc32());
    unsigned char h[32];
    sha256(seed, 16 + n, h);
    for (int i = 0; i < 16; i++) salt[i] = h[i];
}

/* ---------- disk ---------- */

static int read_copy(int copy, unsigned int *gen_out) {
    unsigned char buf[DISK_BYTES];
    unsigned int lba = USERS_LBA + (unsigned int)copy * USERS_COPY_SECTORS;

    for (int s = 0; s < USERS_COPY_SECTORS; s++) {
        if (ata_read_sector(lba + (unsigned int)s, buf + s * 512) != 0) return -1;
    }
    if (rd32(buf) != USERS_MAGIC || rd32(buf + 4) != USERS_VERSION) return -1;

    unsigned int gen = rd32(buf + 8);
    unsigned int n = rd32(buf + 12);
    unsigned int crc = rd32(buf + 16);
    if (n > USER_MAX) return -1;

    wr32(buf + 16, 0);
    if (crc32(buf, DISK_BYTES) != crc) return -1;

    for (unsigned int i = 0; i < n; i++) {
        const unsigned char *src = buf + HEADER_BYTES + i * sizeof(struct user);
        unsigned char *dst = (unsigned char *)&table[i];
        for (unsigned int j = 0; j < sizeof(struct user); j++) dst[j] = src[j];
    }
    count = (int)n;
    *gen_out = gen;
    return 0;
}

/* The admin account (uid 0) lives in the same table as everybody else, so its
   password is saved and hashed exactly like theirs. It starts without a
   password: that means "live system", anybody at the keyboard is admin. */
static void ensure_admin(void) {
    if (find("admin") >= 0 || count >= USER_MAX) return;
    struct user *u = &table[count];
    wipe(u, sizeof(*u));
    const char *n = "admin";
    for (int i = 0; n[i]; i++) u->name[i] = n[i];
    u->uid = 0;
    u->flags = FLAG_SUDO;
    count++;
}

int users_init(void) {
    unsigned int gen0 = 0, gen1 = 0;
    struct user saved[USER_MAX];
    int saved_count;
    int ok0, ok1;

    count = 0;
    ok0 = read_copy(0, &gen0);
    saved_count = count;
    for (int i = 0; i < USER_MAX; i++) saved[i] = table[i];
    ok1 = read_copy(1, &gen1);

    if (ok0 == 0 && (ok1 != 0 || gen0 > gen1)) {
        /* copy 0 is the newest valid one */
        count = saved_count;
        for (int i = 0; i < USER_MAX; i++) table[i] = saved[i];
        generation = gen0;
        active_copy = 0;
    } else if (ok1 == 0) {
        generation = gen1;
        active_copy = 1;
    } else {
        count = 0;
        generation = 0;
        active_copy = 1;
        for (int i = 0; i < USER_MAX; i++) wipe(&table[i], sizeof(struct user));
    }
    for (int i = 0; i < USER_MAX; i++) wipe(&saved[i], sizeof(struct user));
    ensure_admin();
    return count;                      /* all accounts, admin included */
}

int users_save(void) {
    unsigned char buf[DISK_BYTES];
    int target = 1 - active_copy;
    unsigned int gen = generation + 1;

    for (int i = 0; i < DISK_BYTES; i++) buf[i] = 0;
    wr32(buf, USERS_MAGIC);
    wr32(buf + 4, USERS_VERSION);
    wr32(buf + 8, gen);
    wr32(buf + 12, (unsigned int)count);
    for (int i = 0; i < count; i++) {
        unsigned char *dst = buf + HEADER_BYTES + (unsigned int)i * sizeof(struct user);
        const unsigned char *src = (const unsigned char *)&table[i];
        for (unsigned int j = 0; j < sizeof(struct user); j++) dst[j] = src[j];
    }
    wr32(buf + 16, crc32(buf, DISK_BYTES));

    unsigned int lba = USERS_LBA + (unsigned int)target * USERS_COPY_SECTORS;
    for (int s = 0; s < USERS_COPY_SECTORS; s++) {
        if (ata_write_sector(lba + (unsigned int)s, buf + s * 512) != 0) return USERS_E_IO;
    }
    ata_flush();

    generation = gen;
    active_copy = target;
    return USERS_OK;
}

/* ---------- account operations ---------- */

int users_count(void) {
    int n = 0;
    for (int i = 0; i < count; i++) if (table[i].uid != 0) n++;
    return n;
}

const char *users_name(int index) {
    static char tmp[USER_NAME_MAX + 1];
    int k = 0;
    if (index < 0) return 0;
    for (int i = 0; i < count; i++) {
        if (table[i].uid == 0) continue;               /* the admin account is not listed as a user */
        if (k++ == index) { entry_name(&table[i], tmp); return tmp; }
    }
    return 0;
}

const char *users_name_of_uid(unsigned int uid) {
    static char tmp[USER_NAME_MAX + 1];
    for (int i = 0; i < count; i++) {
        if (table[i].uid == uid) { entry_name(&table[i], tmp); return tmp; }
    }
    if (uid == 0) return "admin";
    return 0;
}

int users_can_sudo(const char *name) {
    int i = find(name);
    return i >= 0 && (table[i].uid == 0 || (table[i].flags & FLAG_SUDO) != 0);
}

int users_set_sudo(const char *name, int allowed) {
    int i = find(name);
    if (i < 0) return USERS_E_NOUSER;
    if (table[i].uid == 0) return USERS_E_ADMIN;        /* admin always may */
    if (allowed) table[i].flags |= FLAG_SUDO; else table[i].flags &= ~FLAG_SUDO;
    return USERS_OK;
}

int users_exists(const char *name) { return find(name) >= 0; }

int users_has_password(const char *name) {
    int i = find(name);
    return i >= 0 && (table[i].flags & FLAG_HAS_PASSWORD) != 0;
}

int users_uid(const char *name) {
    int i = find(name);
    return i < 0 ? -1 : (int)table[i].uid;
}

int users_add(const char *name) {
    if (!name_valid(name)) return USERS_E_NAME;
    if (str_eq(name, "admin") || str_eq(name, "root")) return USERS_E_RESERVED;
    if (find(name) >= 0) return USERS_E_EXISTS;
    if (count >= USER_MAX) return USERS_E_FULL;

    unsigned int uid = FIRST_UID;
    for (int i = 0; i < count; i++) {
        if (table[i].uid >= uid) uid = table[i].uid + 1;
    }

    struct user *u = &table[count];
    wipe(u, sizeof(*u));
    int n = str_len(name);
    for (int i = 0; i < n; i++) u->name[i] = name[i];
    u->uid = uid;
    count++;
    return USERS_OK;
}

int users_delete(const char *name) {
    int i = find(name);
    if (i < 0) return USERS_E_NOUSER;
    if (table[i].uid == 0) return USERS_E_ADMIN;        /* the admin account cannot be deleted */
    for (int j = i; j < count - 1; j++) table[j] = table[j + 1];
    wipe(&table[count - 1], sizeof(struct user));
    count--;
    return USERS_OK;
}

int users_set_password(const char *name, const char *password) {
    int i = find(name);
    if (i < 0) return USERS_E_NOUSER;
    int n = str_len(password);
    if (n < PW_MIN || n > PW_MAX) return USERS_E_PWLEN;

    make_salt(table[i].salt, name);
    derive(table[i].salt, password, table[i].hash);
    table[i].flags |= FLAG_HAS_PASSWORD;
    return USERS_OK;
}

int users_check_password(const char *name, const char *password) {
    int i = find(name);
    if (i < 0 || !(table[i].flags & FLAG_HAS_PASSWORD)) return 0;
    if (str_len(password) > PW_MAX) return 0;

    unsigned char h[32];
    derive(table[i].salt, password, h);
    unsigned char diff = 0;                       /* compare without stopping early */
    for (int j = 0; j < 32; j++) diff |= (unsigned char)(h[j] ^ table[i].hash[j]);
    wipe(h, sizeof(h));
    return diff == 0;
}

/* ---------- self-test ---------- */

static int fail_count;

static void check(int cond, const char *what) {
    print("  ");
    print(cond ? "ok    " : "FAIL  ");
    print(what);
    print("\n");
    if (!cond) fail_count++;
}

static int hash_is(const char *text, const unsigned char *expect) {
    unsigned char h[32];
    sha256(text, (unsigned int)str_len(text), h);
    for (int i = 0; i < 32; i++) if (h[i] != expect[i]) return 0;
    return 1;
}

void users_selftest(void) {
    static const unsigned char abc[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad };
    static const unsigned char two_block[32] = {
        0x24,0x8d,0x6a,0x61,0xd2,0x06,0x38,0xb8,0xe5,0xc0,0x26,0x93,0x0c,0x3e,0x60,0x39,
        0xa3,0x3c,0xe4,0x59,0x64,0xff,0x21,0x67,0xf6,0xec,0xed,0xd4,0x19,0xdb,0x06,0xc1 };

    struct user backup[USER_MAX];
    int backup_count = count;
    unsigned int backup_gen = generation;
    int backup_copy = active_copy;
    for (int i = 0; i < USER_MAX; i++) backup[i] = table[i];
    fail_count = 0;

    print("Account self-test:\n");

    check(hash_is("abc", abc), "SHA-256 of \"abc\" is correct");
    check(hash_is("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", two_block),
          "SHA-256 over two blocks is correct");

    /* saving and loading gives back the same table */
    int saved = users_save();
    for (int i = 0; i < USER_MAX; i++) wipe(&table[i], sizeof(struct user));
    count = 0;
    int loaded = users_init();
    int same = (saved == USERS_OK && loaded == backup_count);
    for (int i = 0; same && i < backup_count; i++) {
        const unsigned char *a = (const unsigned char *)&table[i];
        const unsigned char *b = (const unsigned char *)&backup[i];
        for (unsigned int j = 0; j < sizeof(struct user); j++) if (a[j] != b[j]) same = 0;
    }
    check(same, "saved accounts are read back unchanged from disk");

    /* everything below only touches memory */
    check(users_add("") == USERS_E_NAME, "empty name is refused");
    check(users_add("Bob") == USERS_E_NAME, "capital letters are refused");
    check(users_add("1abc") == USERS_E_NAME, "name starting with a digit is refused");
    check(users_add("a b") == USERS_E_NAME, "space in a name is refused");
    check(users_add("abcdefghijklmnopq") == USERS_E_NAME, "name longer than 16 is refused");
    check(users_add("admin") == USERS_E_RESERVED && users_add("root") == USERS_E_RESERVED,
          "admin and root are reserved");

    for (int i = 0; i < USER_MAX; i++) wipe(&table[i], sizeof(struct user));   /* start from an empty table */
    count = 0;
    ensure_admin();
    check(count == 1 && users_count() == 0 && users_uid("admin") == 0, "admin account exists, is uid 0 and is not listed as a user");
    check(users_delete("admin") == USERS_E_ADMIN, "admin account cannot be deleted");
    check(users_can_sudo("admin") == 1 && users_set_sudo("admin", 0) == USERS_E_ADMIN, "admin can always sudo");
    check(users_has_password("admin") == 0 && users_check_password("admin", "anything") == 0, "fresh admin has no password");
    check(users_set_password("admin", "adminpw1") == USERS_OK && users_check_password("admin", "adminpw1") == 1 &&
          users_check_password("admin", "adminpw2") == 0, "admin password is set and checked like any other");
    check(users_add("_t1") == USERS_OK && users_add("_t2") == USERS_OK, "two users are created");
    check(users_add("_t1") == USERS_E_EXISTS, "duplicate user is refused");
    check(users_uid("_t1") == 1000 && users_uid("_t2") == 1001, "user ids count up from 1000");
    check(users_count() == 2 && users_name_of_uid(1001) && str_eq(users_name_of_uid(1001), "_t2") &&
          users_name_of_uid(4242) == 0, "users are listed without admin and found by uid");
    check(users_can_sudo("_t1") == 0 && users_set_sudo("_t1", 1) == USERS_OK && users_can_sudo("_t1") == 1 &&
          users_can_sudo("_t2") == 0 && users_set_sudo("_t1", 0) == USERS_OK && users_can_sudo("_t1") == 0,
          "sudo right can be given and taken away per user");
    check(users_set_sudo("nobody", 1) == USERS_E_NOUSER, "sudo right for a missing user is refused");
    check(users_check_password("_t1", "pass1234") == 0, "user without password cannot log in");
    check(users_set_password("_t1", "abc") == USERS_E_PWLEN, "password shorter than 4 is refused");
    check(users_set_password("nobody", "pass1234") == USERS_E_NOUSER, "password for a missing user is refused");

    check(users_set_password("_t1", "pass1234") == USERS_OK &&
          users_set_password("_t2", "pass1234") == USERS_OK, "passwords are set");
    check(users_check_password("_t1", "pass1234") == 1, "correct password is accepted");
    check(users_check_password("_t1", "pass1235") == 0 && users_check_password("_t1", "") == 0 &&
          users_check_password("_t1", "pass12345") == 0, "wrong passwords are rejected");
    {
        int differ = 0;
        for (int j = 0; j < 32; j++) if (table[1].hash[j] != table[2].hash[j]) differ = 1;
        int salts = 0;
        for (int j = 0; j < 16; j++) if (table[1].salt[j] != table[2].salt[j]) salts = 1;
        check(differ && salts, "same password gives different salt and hash");
    }

    for (int i = count; i < USER_MAX; i++) {
        char nm[4] = { '_', 'f', (char)('a' + i), 0 };
        users_add(nm);
    }
    check(users_add("_over") == USERS_E_FULL, "table is full at USER_MAX entries");

    /* put the real accounts back (the disk was never changed by the tests above) */
    for (int i = 0; i < USER_MAX; i++) table[i] = backup[i];
    count = backup_count;
    if (saved == USERS_OK) {                 /* the save in the test wrote the other copy */
        generation = backup_gen + 1;
        active_copy = 1 - backup_copy;
    } else {
        generation = backup_gen;
        active_copy = backup_copy;
    }
    for (int i = 0; i < USER_MAX; i++) wipe(&backup[i], sizeof(struct user));

    print(fail_count ? "Account self-test: FAILED\n" : "Account self-test: PASSED\n");
}
