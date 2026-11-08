#include "fs.h"
#include "disk.h"
#include "screen.h"

/*
 * SimorghFS v0.4.2 - crash-safe filesystem
 *
 * Disk layout (from FS_START_LBA):
 *   [0..1]  table copy 0   (2 sectors)
 *   [2..3]  table copy 1   (2 sectors)
 *   [4..]   file data: every file has TWO slots (A/B) of MAX_FILE_SECTORS
 *
 * Rules:
 *   1. Live data is never overwritten. A write goes to the inactive slot.
 *   2. The change becomes real only when a new table copy is written
 *      (alternating copies, generation number, CRC32 over the whole table).
 *   3. On boot the valid copy with the highest generation wins.
 *      A torn/half-written copy fails its CRC and is ignored.
 *   4. Every file has a CRC32 of its data, checked on read.
 */

#define FS_ROOT 255
#define FS_VERSION 3
#define FS_TABLE_SECTORS 2
#define FS_TABLE_COPIES 2
#define FS_AREA_SECTORS (FS_TABLE_SECTORS * FS_TABLE_COPIES)
#define FS_TABLE_BYTES (FS_TABLE_SECTORS * 512)
#define FS_HEADER_BYTES 12
#define FS_ENTRY_BYTES (4 + MAX_FILENAME + 8)
#define CRC_INIT 0xFFFFFFFFu

#define COPY_OK 0
#define COPY_BAD 1
#define COPY_IOERR 2

struct file_entry {
    char name[MAX_FILENAME];
    unsigned int size;
    unsigned int crc;
    unsigned char used;
    unsigned char type;
    unsigned char parent;
    unsigned char slot;
};

static struct file_entry files[MAX_FILES];
static struct file_entry snap[MAX_FILES];
static unsigned char tbuf[FS_TABLE_BYTES];
static int cwd = -1;
static int fs_state = FS_STATE_OK;
static unsigned int generation = 0;
static int active_copy = 1;
static int fault_countdown = -1; /* selftest only: simulated power loss */

_Static_assert(FS_HEADER_BYTES + MAX_FILES * FS_ENTRY_BYTES <= FS_TABLE_BYTES,
               "file table does not fit in the table copy");
_Static_assert(MAX_FILES < FS_ROOT, "MAX_FILES must be below FS_ROOT");

/* ---------- small helpers ---------- */

static int str_eq(const char *a, const char *b) {
    int i = 0;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) return 0;
        i++;
    }
    return a[i] == b[i];
}

static int str_len(const char *s) {
    int i = 0;
    while (s[i] != '\0') i++;
    return i;
}

static void str_copy(char *dst, const char *src) {
    int i = 0;
    while (src[i] != '\0' && i < MAX_FILENAME - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static int name_valid(const char *name) {
    int len = str_len(name);
    if (len == 0) return 0;
    if (len >= MAX_FILENAME) return 0;
    if (str_eq(name, ".") || str_eq(name, "..")) return 0;
    for (int i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c <= ' ' || c >= 127 || c == '/') return 0;
    }
    return 1;
}

static unsigned int crc_update(unsigned int crc, const unsigned char *d, unsigned int n) {
    for (unsigned int i = 0; i < n; i++) {
        crc ^= d[i];
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return crc;
}

static unsigned int rd32(const unsigned char *q) {
    return (unsigned int)q[0] | ((unsigned int)q[1] << 8) |
           ((unsigned int)q[2] << 16) | ((unsigned int)q[3] << 24);
}

static void wr32(unsigned char *q, unsigned int v) {
    q[0] = (unsigned char)(v);
    q[1] = (unsigned char)(v >> 8);
    q[2] = (unsigned char)(v >> 16);
    q[3] = (unsigned char)(v >> 24);
}

static unsigned char cwd_byte(void) {
    return (cwd == -1) ? FS_ROOT : (unsigned char)cwd;
}

static int find_in_cwd(const char *name) {
    unsigned char parent = cwd_byte();
    for (int i = 0; i < MAX_FILES; i++) {
        if (files[i].used && files[i].parent == parent && str_eq(files[i].name, name)) {
            return i;
        }
    }
    return -1;
}

static unsigned int file_lba(int i, int slot) {
    return FS_START_LBA + FS_AREA_SECTORS +
           (unsigned int)((i * 2 + slot) * MAX_FILE_SECTORS);
}

static unsigned int table_lba(int copy) {
    return FS_START_LBA + (unsigned int)(copy * FS_TABLE_SECTORS);
}

/* All disk writes go through here (lets the selftest simulate power loss). */
static int disk_write(unsigned int lba, unsigned char *buf) {
    if (fault_countdown == 0) return -1;
    if (fault_countdown > 0) fault_countdown--;
    return ata_write_sector(lba, buf);
}

/* ---------- in-memory table snapshot / rollback ---------- */

static void entry_copy(struct file_entry *dst, const struct file_entry *src) {
    for (int j = 0; j < MAX_FILENAME; j++) dst->name[j] = src->name[j];
    dst->size = src->size;
    dst->crc = src->crc;
    dst->used = src->used;
    dst->type = src->type;
    dst->parent = src->parent;
    dst->slot = src->slot;
}

static void snapshot(void) {
    for (int i = 0; i < MAX_FILES; i++) entry_copy(&snap[i], &files[i]);
}

static void rollback(void) {
    for (int i = 0; i < MAX_FILES; i++) entry_copy(&files[i], &snap[i]);
}

static void table_clear(void) {
    for (int i = 0; i < MAX_FILES; i++) {
        files[i].used = 0;
        files[i].type = FS_TYPE_FILE;
        files[i].parent = FS_ROOT;
        files[i].slot = 0;
        files[i].name[0] = '\0';
        files[i].size = 0;
        files[i].crc = 0;
    }
}

/* Checks a table that was just loaded from disk. Returns 1 if it is sane. */
static int table_valid(void) {
    for (int i = 0; i < MAX_FILES; i++) {
        if (!files[i].used) continue;

        if (files[i].type != FS_TYPE_FILE && files[i].type != FS_TYPE_DIR) return 0;

        if (files[i].name[MAX_FILENAME - 1] != '\0') return 0;
        if (!name_valid(files[i].name)) return 0;

        if (files[i].slot > 1) return 0;

        if (files[i].type == FS_TYPE_FILE) {
            if (files[i].size > MAX_FILE_SECTORS * 512) return 0;
        } else {
            if (files[i].size != 0) return 0;
            if (files[i].crc != 0) return 0;
            if (files[i].slot != 0) return 0;
        }

        unsigned char p = files[i].parent;
        if (p != FS_ROOT) {
            if (p >= MAX_FILES || p == i) return 0;
            if (!files[p].used || files[p].type != FS_TYPE_DIR) return 0;
        }
    }

    for (int i = 0; i < MAX_FILES; i++) {
        if (!files[i].used) continue;
        int cur = i;
        int steps = 0;
        while (files[cur].parent != FS_ROOT) {
            if (++steps > MAX_FILES) return 0;
            cur = files[cur].parent;
        }
    }

    for (int i = 0; i < MAX_FILES; i++) {
        if (!files[i].used) continue;
        for (int j = i + 1; j < MAX_FILES; j++) {
            if (files[j].used && files[j].parent == files[i].parent &&
                str_eq(files[i].name, files[j].name)) return 0;
        }
    }
    return 1;
}

/* ---------- table (de)serialization ---------- */

static void table_serialize(unsigned int gen) {
    for (int i = 0; i < FS_TABLE_BYTES; i++) tbuf[i] = 0;
    tbuf[0] = 'S';
    tbuf[1] = 'F';
    tbuf[2] = 'S';
    tbuf[3] = FS_VERSION;
    wr32(tbuf + 4, gen);

    unsigned char *p = tbuf + FS_HEADER_BYTES;
    for (int i = 0; i < MAX_FILES; i++) {
        p[0] = files[i].used;
        p[1] = files[i].type;
        p[2] = files[i].parent;
        p[3] = files[i].slot;
        int ended = 0;
        for (int j = 0; j < MAX_FILENAME; j++) {
            char c = ended ? '\0' : files[i].name[j];
            if (c == '\0') ended = 1;
            p[4 + j] = (unsigned char)c;
        }
        wr32(p + 4 + MAX_FILENAME, files[i].size);
        wr32(p + 8 + MAX_FILENAME, files[i].crc);
        p += FS_ENTRY_BYTES;
    }

    /* crc field (bytes 8..11) is still zero here */
    wr32(tbuf + 8, ~crc_update(CRC_INIT, tbuf, FS_TABLE_BYTES));
}

static int table_parse(void) {
    unsigned char *p = tbuf + FS_HEADER_BYTES;
    for (int i = 0; i < MAX_FILES; i++) {
        if (p[0] > 1) return -1;
        files[i].used = p[0];
        files[i].type = p[1];
        files[i].parent = p[2];
        files[i].slot = p[3];
        for (int j = 0; j < MAX_FILENAME; j++) {
            files[i].name[j] = (char)p[4 + j];
        }
        files[i].size = rd32(p + 4 + MAX_FILENAME);
        files[i].crc = rd32(p + 8 + MAX_FILENAME);
        p += FS_ENTRY_BYTES;
    }
    return 0;
}

/* Loads table copy c into tbuf and verifies magic + CRC. */
static int read_copy(int c, unsigned int *gen, int *blank) {
    *blank = 0;
    *gen = 0;

    for (int s = 0; s < FS_TABLE_SECTORS; s++) {
        if (ata_read_sector(table_lba(c) + s, tbuf + (s * 512)) != 0) return COPY_IOERR;
    }

    int all_zero = 1;
    for (int i = 0; i < FS_TABLE_BYTES; i++) {
        if (tbuf[i] != 0) { all_zero = 0; break; }
    }
    *blank = all_zero;

    if (!(tbuf[0] == 'S' && tbuf[1] == 'F' && tbuf[2] == 'S' && tbuf[3] == FS_VERSION)) {
        return COPY_BAD;
    }

    unsigned int stored = rd32(tbuf + 8);
    wr32(tbuf + 8, 0);
    unsigned int crc = ~crc_update(CRC_INIT, tbuf, FS_TABLE_BYTES);
    wr32(tbuf + 8, stored);
    if (crc != stored) return COPY_BAD;

    *gen = rd32(tbuf + 4);
    return COPY_OK;
}

/* ---------- init / commit / format ---------- */

void fs_init(void) {
    unsigned int gen[2];
    int st[2];
    int blank[2];

    table_clear();
    cwd = -1;
    fs_state = FS_STATE_OK;
    generation = 0;
    active_copy = 1;
    gen[0] = 0;
    gen[1] = 0;

    for (int c = 0; c < 2; c++) {
        st[c] = read_copy(c, &gen[c], &blank[c]);
    }

    int first = -1;
    int second = -1;
    if (st[0] == COPY_OK && st[1] == COPY_OK) {
        if (gen[0] >= gen[1]) { first = 0; second = 1; }
        else { first = 1; second = 0; }
    } else if (st[0] == COPY_OK) {
        first = 0;
    } else if (st[1] == COPY_OK) {
        first = 1;
    }

    for (int k = 0; k < 2; k++) {
        int c = (k == 0) ? first : second;
        unsigned int g;
        int b;
        if (c < 0) continue;
        if (read_copy(c, &g, &b) != COPY_OK) continue;
        if (table_parse() == 0 && table_valid()) {
            generation = g;
            active_copy = c;
            return;
        }
        table_clear();
    }

    table_clear();

    if (st[0] == COPY_IOERR || st[1] == COPY_IOERR) {
        fs_state = FS_STATE_IOERR;
        return;
    }

    /* Both areas completely blank: brand new empty filesystem.
       Anything else is unknown data that we must not overwrite. */
    if (blank[0] && blank[1]) return;

    fs_state = FS_STATE_BAD;
}

int fs_status(void) {
    return fs_state;
}

/* Writes the table to the INACTIVE copy with generation+1, then verifies it.
   Only after this succeeds does the change exist on disk. */
static int fs_commit(void) {
    if (fs_state != FS_STATE_OK) return -1;

    int target = 1 - active_copy;
    unsigned int gen = generation + 1;
    unsigned int rg;
    int rb;

    /* new data must be durable BEFORE the table points to it */
    if (ata_flush() != 0) return -1;

    table_serialize(gen);
    for (int s = 0; s < FS_TABLE_SECTORS; s++) {
        if (disk_write(table_lba(target) + s, tbuf + (s * 512)) != 0) return -1;
    }

    /* make the table itself durable */
    if (ata_flush() != 0) return -1;

    if (read_copy(target, &rg, &rb) != COPY_OK || rg != gen) return -1;
	generation = gen;
    	active_copy = target;
	return 0;
}

int fs_format(void) {
    table_clear();
    cwd = -1;
    fs_state = FS_STATE_OK;
    generation = 0;
    active_copy = 1;

    /* write both copies so no stale older table can survive */
    if (fs_commit() != 0 || fs_commit() != 0) {
        fs_state = FS_STATE_IOERR;
        return FS_ERR_DISK;
    }
    return FS_OK;
}

/* ---------- operations ---------- */

int fs_create(const char *name) {
    if (fs_state != FS_STATE_OK) return FS_ERR_CORRUPT;
    if (!name_valid(name)) return FS_ERR_BADNAME;
    if (find_in_cwd(name) != -1) return FS_ERR_EXISTS;
    for (int i = 0; i < MAX_FILES; i++) {
        if (!files[i].used) {
            snapshot();
            files[i].used = 1;
            files[i].type = FS_TYPE_FILE;
            files[i].parent = cwd_byte();
            str_copy(files[i].name, name);
            files[i].slot = 0;
            files[i].size = 0;
            files[i].crc = 0;
            if (fs_commit() != 0) {
                rollback();
                return FS_ERR_DISK;
            }
            return FS_OK;
        }
    }
    return FS_ERR_FULL;
}

int fs_mkdir(const char *name) {
    if (fs_state != FS_STATE_OK) return FS_ERR_CORRUPT;
    if (!name_valid(name)) return FS_ERR_BADNAME;
    if (find_in_cwd(name) != -1) return FS_ERR_EXISTS;
    for (int i = 0; i < MAX_FILES; i++) {
        if (!files[i].used) {
            snapshot();
            files[i].used = 1;
            files[i].type = FS_TYPE_DIR;
            files[i].parent = cwd_byte();
            str_copy(files[i].name, name);
            files[i].slot = 0;
            files[i].size = 0;
            files[i].crc = 0;
            if (fs_commit() != 0) {
                rollback();
                return FS_ERR_DISK;
            }
            return FS_OK;
        }
    }
    return FS_ERR_FULL;
}

int fs_chdir(const char *name) {
    if (str_eq(name, ".")) return FS_OK;
    if (str_eq(name, "/")) { cwd = -1; return FS_OK; }
    if (str_eq(name, "..")) {
        if (cwd == -1) return FS_OK;
        unsigned char parent = files[cwd].parent;
        cwd = (parent == FS_ROOT) ? -1 : (int)parent;
        return FS_OK;
    }
    int idx = find_in_cwd(name);
    if (idx == -1) return FS_ERR_NOFILE;
    if (files[idx].type != FS_TYPE_DIR) return FS_ERR_NOTDIR;
    cwd = idx;
    return FS_OK;
}

void fs_pwd(char *buffer, unsigned int capacity) {
    int chain[MAX_FILES];
    unsigned char seen[MAX_FILES] = {0};
    int depth = 0;
    int cur = cwd;
    unsigned int pos = 0;

    if (!buffer || capacity == 0) return;
    buffer[0] = '\0';

    while (cur != -1) {
        if (cur < 0 || cur >= MAX_FILES) return;
        if (!files[cur].used || files[cur].type != FS_TYPE_DIR) return;
        if (seen[cur] || depth >= MAX_FILES) return;

        seen[cur] = 1;
        chain[depth++] = cur;

        unsigned char parent = files[cur].parent;
        cur = (parent == FS_ROOT) ? -1 : (int)parent;
    }

    if (depth == 0) {
        if (capacity > 1) {
            buffer[0] = '/';
            buffer[1] = '\0';
        }
        return;
    }

    for (int i = depth - 1; i >= 0; i--) {
        if (pos + 1 < capacity) buffer[pos++] = '/';

        const char *name = files[chain[i]].name;
        for (unsigned int j = 0;
             j < MAX_FILENAME && name[j] != '\0' && pos + 1 < capacity;
             j++) {
            buffer[pos++] = name[j];
        }
    }

    buffer[pos] = '\0';
}

/* Copy-on-write: new data goes to the inactive slot, the old data stays
   valid until the table commit succeeds. */
int fs_write(const char *name, const unsigned char *data, unsigned int size) {
    if (fs_state != FS_STATE_OK) return FS_ERR_CORRUPT;
    if (!name_valid(name)) return FS_ERR_BADNAME;
    unsigned int max_bytes = MAX_FILE_SECTORS * 512;
    if (size > max_bytes) return FS_ERR_TOOLARGE;
    int idx = find_in_cwd(name);
    if (idx == -1) return FS_ERR_NOFILE;
    if (files[idx].type != FS_TYPE_FILE) return FS_ERR_ISDIR;

    int new_slot = 1 - (int)files[idx].slot;
    unsigned int base = file_lba(idx, new_slot);
    unsigned int sectors = size ? ((size + 511) / 512) : 0;
    unsigned char buffer[512];
    unsigned int written = 0;
    unsigned int crc = CRC_INIT;

    for (unsigned int s = 0; s < sectors; s++) {
        unsigned int chunk = size - written;
        if (chunk > 512) chunk = 512;
        for (unsigned int j = 0; j < 512; j++) {
            buffer[j] = (j < chunk) ? data[written + j] : 0;
        }
        crc = crc_update(crc, buffer, chunk);
        written += chunk;
        /* failure here is harmless: the table still points at the old slot */
        if (disk_write(base + s, buffer) != 0) return FS_ERR_DISK;
    }

    snapshot();
    files[idx].slot = (unsigned char)new_slot;
    files[idx].size = size;
    files[idx].crc = ~crc;
    if (fs_commit() != 0) {
        rollback();
        return FS_ERR_DISK;
    }
    return FS_OK;
}

int fs_read(const char *name, unsigned char *buffer, unsigned int buffer_capacity, unsigned int *size) {
    if (fs_state != FS_STATE_OK) return FS_ERR_CORRUPT;
    if (!name_valid(name)) return FS_ERR_BADNAME;
    int idx = find_in_cwd(name);
    if (idx == -1) return FS_ERR_NOFILE;
    if (files[idx].type != FS_TYPE_FILE) return FS_ERR_ISDIR;
    if (files[idx].size > buffer_capacity) return FS_ERR_TOOBIG_BUFFER;

    unsigned int total = files[idx].size;
    unsigned int sectors = total ? ((total + 511) / 512) : 0;
    unsigned int base = file_lba(idx, files[idx].slot);
    unsigned int read_count = 0;
    unsigned int crc = CRC_INIT;
    unsigned char sector_buf[512];

    for (unsigned int s = 0; s < sectors; s++) {
        if (ata_read_sector(base + s, sector_buf) != 0) return FS_ERR_DISK;
        unsigned int chunk = total - read_count;
        if (chunk > 512) chunk = 512;
        crc = crc_update(crc, sector_buf, chunk);
        for (unsigned int j = 0; j < chunk; j++) {
            buffer[read_count + j] = sector_buf[j];
        }
        read_count += chunk;
    }

    if (~crc != files[idx].crc) return FS_ERR_CORRUPT;

    *size = total;
    return FS_OK;
}

int fs_delete(const char *name) {
    if (fs_state != FS_STATE_OK) return FS_ERR_CORRUPT;
    if (!name_valid(name)) return FS_ERR_BADNAME;
    int idx = find_in_cwd(name);
    if (idx == -1) return FS_ERR_NOFILE;
    if (files[idx].type == FS_TYPE_DIR) {
        unsigned char parent = (unsigned char)idx;
        for (int i = 0; i < MAX_FILES; i++) {
            if (files[i].used && files[i].parent == parent) return FS_ERR_NOTEMPTY;
        }
    }
    snapshot();
    files[idx].used = 0;
    files[idx].name[0] = '\0';
    files[idx].size = 0;
    files[idx].crc = 0;
    files[idx].slot = 0;
    if (fs_commit() != 0) {
        rollback();
        return FS_ERR_DISK;
    }
    return FS_OK;
}

int fs_move(const char *name, const char *dest) {
    if (fs_state != FS_STATE_OK) return FS_ERR_CORRUPT;
    if (!name_valid(name)) return FS_ERR_BADNAME;
    int idx = find_in_cwd(name);
    if (idx == -1) return FS_ERR_NOFILE;

    int destidx = find_in_cwd(dest);
    if (destidx != -1 && files[destidx].type == FS_TYPE_DIR) {
        if (destidx == idx) return FS_ERR_CYCLE;

        if (files[idx].type == FS_TYPE_DIR) {
            int cur = destidx;
            for (int depth = 0; ; depth++) {
                if (cur == idx) return FS_ERR_CYCLE;
                if (depth >= MAX_FILES) return FS_ERR_CYCLE;
                unsigned char next = files[cur].parent;
                if (next == FS_ROOT) break;
                if (next >= MAX_FILES || !files[next].used ||
                    files[next].type != FS_TYPE_DIR) {
                    return FS_ERR_CYCLE;
                }
                cur = (int)next;
            }
        }

        unsigned char destparent = (unsigned char)destidx;
        for (int i = 0; i < MAX_FILES; i++) {
            if (files[i].used && files[i].parent == destparent &&
                str_eq(files[i].name, files[idx].name)) {
                return FS_ERR_EXISTS;
            }
        }

        snapshot();
        files[idx].parent = destparent;
        if (fs_commit() != 0) {
            rollback();
            return FS_ERR_DISK;
        }
        return FS_OK;
    }

    if (destidx != -1) return FS_ERR_EXISTS;
    if (!name_valid(dest)) return FS_ERR_BADNAME;

    snapshot();
    str_copy(files[idx].name, dest);
    if (fs_commit() != 0) {
        rollback();
        return FS_ERR_DISK;
    }
    return FS_OK;
}

int fs_copy(const char *name, const char *dest) {
    if (fs_state != FS_STATE_OK) return FS_ERR_CORRUPT;
    if (!name_valid(name)) return FS_ERR_BADNAME;
    int idx = find_in_cwd(name);
    if (idx == -1) return FS_ERR_NOFILE;
    if (files[idx].type != FS_TYPE_FILE) return FS_ERR_ISDIR;

    unsigned char target_parent = cwd_byte();
    char target_name[MAX_FILENAME];
    str_copy(target_name, files[idx].name);

    int destidx = find_in_cwd(dest);
    if (destidx != -1 && files[destidx].type == FS_TYPE_DIR) {
        target_parent = (unsigned char)destidx;
    } else {
        if (!name_valid(dest)) return FS_ERR_BADNAME;
        str_copy(target_name, dest);
    }

    for (int i = 0; i < MAX_FILES; i++) {
        if (files[i].used && files[i].parent == target_parent &&
            str_eq(files[i].name, target_name)) {
            return FS_ERR_EXISTS;
        }
    }

    int newidx = -1;
    for (int i = 0; i < MAX_FILES; i++) {
        if (!files[i].used) { newidx = i; break; }
    }
    if (newidx == -1) return FS_ERR_FULL;

    unsigned int size = files[idx].size;
    unsigned int sectors = size ? ((size + 511) / 512) : 0;
    unsigned int src_base = file_lba(idx, files[idx].slot);
    unsigned int dst_base = file_lba(newidx, 0);
    unsigned int copied = 0;
    unsigned int crc = CRC_INIT;
    unsigned char buf[512];

    /* newidx is unused in the committed table, so writing its slot is safe */
    for (unsigned int s = 0; s < sectors; s++) {
        if (ata_read_sector(src_base + s, buf) != 0) return FS_ERR_DISK;
        unsigned int chunk = size - copied;
        if (chunk > 512) chunk = 512;
        crc = crc_update(crc, buf, chunk);
        copied += chunk;
        if (disk_write(dst_base + s, buf) != 0) return FS_ERR_DISK;
    }

    /* do not propagate a damaged source */
    if (~crc != files[idx].crc) return FS_ERR_CORRUPT;

    snapshot();
    files[newidx].used = 1;
    files[newidx].type = FS_TYPE_FILE;
    files[newidx].parent = target_parent;
    str_copy(files[newidx].name, target_name);
    files[newidx].slot = 0;
    files[newidx].size = size;
    files[newidx].crc = ~crc;
    if (fs_commit() != 0) {
        rollback();
        return FS_ERR_DISK;
    }
    return FS_OK;
}

int fs_complete(const char *prefix, char *out, unsigned int out_cap) {
    if (!prefix || !out || out_cap == 0) return -1;
    out[0] = '\0';

    unsigned char parent = cwd_byte();
    int plen = str_len(prefix);
    int count = 0, first = -1;

    for (int i = 0; i < MAX_FILES; i++) {
        if (!files[i].used) continue;
        if (files[i].parent != parent) continue;
        int ok = 1;
        for (int j = 0; j < plen; j++) {
            if (files[i].name[j] == '\0' || files[i].name[j] != prefix[j]) {
                ok = 0; break;
            }
        }
        if (!ok) continue;
        count++;
        if (first < 0) first = i;
    }

    if (count == 0) return -1;
    if (count == 1) {
        const char *nm = files[first].name;
        unsigned int k = 0;
        while (nm[k] && k + 1 < out_cap) { out[k] = nm[k]; k++; }
        if (files[first].type == FS_TYPE_DIR && k + 1 < out_cap) {
            out[k++] = '/';
        }
        out[k] = '\0';
        return 0;
    }
    return count;
}

void fs_list_prefix(const char *prefix) {
    unsigned char parent = cwd_byte();
    int plen = str_len(prefix);
    int any = 0;

    for (int i = 0; i < MAX_FILES; i++) {
        if (!files[i].used) continue;
        if (files[i].parent != parent) continue;
        int ok = 1;
        for (int j = 0; j < plen; j++) {
            if (files[i].name[j] == '\0' || files[i].name[j] != prefix[j]) {
                ok = 0; break;
            }
        }
        if (!ok) continue;
        print(files[i].name);
        if (files[i].type == FS_TYPE_DIR) print("/");
        print("  ");
        any = 1;
    }
    if (any) print("\n");
}

void fs_list(void) {
    int any = 0;
    unsigned char parent = cwd_byte();
    for (int i = 0; i < MAX_FILES; i++) {
        if (files[i].used && files[i].parent == parent) {
            print(files[i].name);
            if (files[i].type == FS_TYPE_DIR) print("/");
            print("\n");
            any = 1;
        }
    }
    if (!any) print("(empty)\n");
}

/* ---------- self-test ---------- */

static void report(const char *test, int ok) {
    print(ok ? "[PASS] " : "[FAIL] ");
    print(test);
    print("\n");
}

static int file_has(const char *name, const char *text) {
    unsigned char b[513];
    unsigned int size = 0;
    unsigned int n = (unsigned int)str_len(text);
    if (fs_read(name, b, 512, &size) != FS_OK) return 0;
    if (size != n) return 0;
    for (unsigned int i = 0; i < n; i++) {
        if (b[i] != (unsigned char)text[i]) return 0;
    }
    return 1;
}

static void selftest_cleanup(void) {
    fs_chdir("/");
    if (fs_chdir("sub") == FS_OK) {
        fs_delete("inside.txt");
        fs_chdir("/");
    }
    fs_delete("t0.txt");
    fs_delete("t1.txt");
    fs_delete("moved.txt");
    fs_delete("copy.txt");
    fs_delete("crash.txt");
    fs_delete("rb.txt");
    fs_delete("sub");
}

void fs_selftest(void) {
    unsigned char buf[513];
    unsigned int size;
    int r;

    print("Running filesystem self-test...\n");

    if (fs_status() != FS_STATE_OK) {
        report("filesystem state is OK", 0);
        return;
    }

    selftest_cleanup();

    {
        char guard = 'X';
        char tiny[1] = {'X'};

        fs_pwd(&guard, 0);
        report("pwd zero capacity leaves buffer unchanged", guard == 'X');

        fs_pwd(tiny, sizeof(tiny));
        report("pwd one-byte buffer is terminated", tiny[0] == '\0');

        r = fs_complete("", &guard, 0);
        report("completion zero capacity rejected", r == -1 && guard == 'X');
    }

    r = fs_create("t1.txt");
    report("create t1.txt", r == FS_OK);

    r = fs_create("t1.txt");
    report("duplicate create rejected", r == FS_ERR_EXISTS);

    r = fs_write("t1.txt", (unsigned char*)"abc", 3);
    report("write t1.txt", r == FS_OK);

    report("read t1.txt matches", file_has("t1.txt", "abc"));

    r = fs_write("nofile.txt", (unsigned char*)"x", 1);
    report("write to missing file rejected", r == FS_ERR_NOFILE);

    r = fs_read("nofile.txt", buf, 512, &size);
    report("read missing file rejected", r == FS_ERR_NOFILE);

    r = fs_create("");
    report("empty name rejected", r == FS_ERR_BADNAME);

    r = fs_write("t1.txt", (unsigned char*)"x", 99999);
    report("oversize write rejected", r == FS_ERR_TOOLARGE);

    fs_create("t0.txt");
    r = fs_write("t0.txt", (unsigned char*)"", 0);
    report("zero-size write ok", r == FS_OK);

    r = fs_read("t0.txt", buf, 512, &size);
    report("zero-size read ok", r == FS_OK && size == 0);

    r = fs_mkdir("sub");
    report("mkdir sub", r == FS_OK);

    r = fs_mkdir("sub");
    report("duplicate mkdir rejected", r == FS_ERR_EXISTS);

    r = fs_chdir("sub");
    report("chdir into sub", r == FS_OK);

    r = fs_create("inside.txt");
    report("create file inside sub", r == FS_OK);

    r = fs_read("t1.txt", buf, 512, &size);
    report("root file hidden from sub", r == FS_ERR_NOFILE);

    r = fs_chdir("..");
    report("chdir back to root", r == FS_OK);

    r = fs_read("t1.txt", buf, 512, &size);
    report("t1.txt visible again at root", r == FS_OK);

    r = fs_delete("sub");
    report("rmdir non-empty rejected", r == FS_ERR_NOTEMPTY);

    r = fs_move("t1.txt", "moved.txt");
    report("mv rename ok", r == FS_OK);

    r = fs_copy("moved.txt", "copy.txt");
    report("cp file ok", r == FS_OK);

    report("copy content matches", file_has("copy.txt", "abc"));

    r = fs_create("..");
    report("name '..' rejected", r == FS_ERR_BADNAME);

    r = fs_mkdir("a/b");
    report("name with '/' rejected", r == FS_ERR_BADNAME);

    r = fs_create("a b");
    report("name with space rejected", r == FS_ERR_BADNAME);

    r = fs_create("bad\x01name");
    report("control char in name rejected", r == FS_ERR_BADNAME);

    r = fs_create("crash.txt");
    report("create crash.txt", r == FS_OK);

    r = fs_write("crash.txt", (unsigned char*)"OLD", 3);
    report("write OLD", r == FS_OK && file_has("crash.txt", "OLD"));

    {
        int crash_ok = 1;
        /* cut the power after 0..4 successful disk writes during an overwrite,
           then "reboot" (fs_init) and check we have either OLD or NEWDATA */
        for (int k = 0; k <= 4; k++) {
            fault_countdown = k;
            fs_write("crash.txt", (unsigned char*)"NEWDATA", 7);
            fault_countdown = -1;
            fs_init();
            if (fs_status() != FS_STATE_OK) { crash_ok = 0; break; }
            if (!(file_has("crash.txt", "OLD") || file_has("crash.txt", "NEWDATA"))) {
                crash_ok = 0;
                break;
            }
            if (fs_write("crash.txt", (unsigned char*)"OLD", 3) != FS_OK) {
                crash_ok = 0;
                break;
            }
        }
        report("power loss during overwrite keeps old or new data", crash_ok);
    }

    fault_countdown = 0;
    r = fs_create("rb.txt");
    fault_countdown = -1;
    report("failed commit rolls back", r == FS_ERR_DISK && find_in_cwd("rb.txt") == -1);

    {
        unsigned char junk[512];
        for (int i = 0; i < 512; i++) junk[i] = 'Z';
        int idx = find_in_cwd("crash.txt");
        if (idx >= 0) {
            ata_write_sector(file_lba(idx, files[idx].slot), junk);
            r = fs_read("crash.txt", buf, 512, &size);
            report("corrupted data detected by checksum", r == FS_ERR_CORRUPT);
        } else {
            report("corrupted data detected by checksum", 0);
        }
    }

    report("filesystem state is OK", fs_status() == FS_STATE_OK);

    selftest_cleanup();

    print("Self-test complete.\n");
}
