/* ext2fs.c - glue between Simorgh OS and the vendored lwext4 library.

   lwext4 does the ext2 work (inodes, directories, block allocation). This file gives it
   what it expects from the outside world:
     - a block device (the second ATA drive, drive 1)
     - a few libc functions (malloc, strcpy, ...), built on the kernel heap
   It deliberately does not include any kernel header, so lwext4's own definitions
   (error numbers, open flags) cannot clash with the kernel's. */

#include <ext4.h>
#include <ext4_blockdev.h>
#include <string.h>
#include <stdlib.h>
#include "ext2fs.h"

/* ---- what we use from the kernel ---- */
extern void  print(const char *s);
extern void  print_dec(unsigned int v);
extern void *kmalloc(size_t n);
extern void *kcalloc(size_t count, size_t size);
extern void *krealloc(void *p, size_t n);
extern void  kfree(void *p);
extern int   ata_read_sector_dev(unsigned int drive, unsigned int lba, unsigned char *buffer);
extern int   ata_write_sector_dev(unsigned int drive, unsigned int lba, unsigned char *buffer);
extern int   ata_flush_dev(unsigned int drive);
extern int   ata_sector_count_dev(unsigned int drive, unsigned int *sectors);

/* ---- libc functions lwext4 expects ---- */
void *malloc(size_t n)                  { return kmalloc(n); }
void *calloc(size_t count, size_t size) { return kcalloc(count, size); }
void *realloc(void *p, size_t n)        { return krealloc(p, n); }
void  free(void *p)                     { kfree(p); }

int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i];
        if (a[i] == '\0') return 0;
    }
    return 0;
}

char *strcpy(char *dst, const char *src) {
    char *d = dst;
    while ((*d++ = *src++)) { }
    return dst;
}

char *strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = '\0';
    return dst;
}

/* insertion sort: lwext4 only sorts a few directory entries at a time */
void qsort(void *base, size_t count, size_t size, int (*cmp)(const void *, const void *)) {
    unsigned char *a = (unsigned char *)base;
    unsigned char tmp[64];
    if (size > sizeof(tmp)) return;
    for (size_t i = 1; i < count; i++) {
        memcpy(tmp, a + i * size, size);
        size_t j = i;
        while (j > 0 && cmp(a + (j - 1) * size, tmp) > 0) {
            memcpy(a + j * size, a + (j - 1) * size, size);
            j--;
        }
        memcpy(a + j * size, tmp, size);
    }
}

int printf(const char *fmt, ...) { (void)fmt; return 0; }   /* debug output is switched off */

/* ---- the block device: drive 1, 512-byte sectors ---- */

#define EXT2_DRIVE 1
#ifndef ENODEV
#define ENODEV 19
#endif

static int bd_open(struct ext4_blockdev *bdev)  { (void)bdev; return EOK; }
static int bd_close(struct ext4_blockdev *bdev) { (void)bdev; return EOK; }
static int bd_lock(struct ext4_blockdev *bdev)   { (void)bdev; return EOK; }   /* one process at a time for now */
static int bd_unlock(struct ext4_blockdev *bdev) { (void)bdev; return EOK; }

static int bd_bread(struct ext4_blockdev *bdev, void *buf, uint64_t blk_id, uint32_t blk_cnt) {
    (void)bdev;
    for (uint32_t i = 0; i < blk_cnt; i++) {
        if (ata_read_sector_dev(EXT2_DRIVE, (unsigned int)(blk_id + i), (unsigned char *)buf + i * 512) != 0) return EIO;
    }
    return EOK;
}

static int bd_bwrite(struct ext4_blockdev *bdev, const void *buf, uint64_t blk_id, uint32_t blk_cnt) {
    (void)bdev;
    for (uint32_t i = 0; i < blk_cnt; i++) {
        if (ata_write_sector_dev(EXT2_DRIVE, (unsigned int)(blk_id + i), (unsigned char *)buf + i * 512) != 0) return EIO;
    }
    return ata_flush_dev(EXT2_DRIVE) == 0 ? EOK : EIO;
}

static uint8_t sector_buf[512];
static struct ext4_blockdev_iface iface = {
    .open = bd_open, .bread = bd_bread, .bwrite = bd_bwrite, .close = bd_close,
    .lock = bd_lock, .unlock = bd_unlock,
    .ph_bsize = 512, .ph_bcnt = 0, .ph_bbuf = sector_buf,
};
static struct ext4_blockdev bdev = { .bdif = &iface, .part_offset = 0, .part_size = 0 };

static int registered = 0;

static const char *err_text(int e) {
    switch (e) {
        case EINVAL:  return "not a usable ext2 filesystem (or features this build does not support)";
        case EIO:     return "disk error";
        case ENOMEM:  return "out of memory";
        case ENOENT:  return "no such file or directory";
        case ENOTSUP: return "not supported";
        default:      return "error";
    }
}

static int mounted = 0;
static int mounted_rw = 0;

/* "/mp" + path, the form lwext4 wants. "" becomes "/mp/" (the root). */
static void mp_path(char *out, const char *path) {
    unsigned int n = 0;
    const char *pre = "/mp";
    while (*pre) out[n++] = *pre++;
    if (path[0] == '\0') out[n++] = '/';
    for (const char *q = path; *q && n < 300; q++) out[n++] = *q;
    out[n] = '\0';
}

static int register_device(void) {
    unsigned int sectors;
    if (ata_sector_count_dev(EXT2_DRIVE, &sectors) != 0) return -ENODEV;
    iface.ph_bcnt = sectors;
    bdev.part_size = (uint64_t)sectors * 512;
    if (!registered) {
        int r = ext4_device_register(&bdev, "ext2");
        if (r != EOK) return -r;
        registered = 1;
    }
    return 0;
}

int ext2_available(void) {
    unsigned int sectors;
    return ata_sector_count_dev(EXT2_DRIVE, &sectors) == 0;
}

int ext2_is_mounted(void) { return mounted; }

int ext2_mount_rw(void) {
    if (mounted) return 0;
    int r = register_device();
    if (r < 0) return r;
    r = ext4_mount("ext2", "/mp/", false);
    if (r != EOK) return -r;
    mounted = 1;
    mounted_rw = 1;

    /* A disk made with "mke2fs -d" is owned by whoever ran it. Make sure the top directory
       belongs to root, so only admin can create or delete home directories. */
    uint32_t uid = 0, gid = 0;
    if (ext4_owner_get("/mp/", &uid, &gid) == EOK && uid != 0) {
        ext4_owner_set("/mp/", 0, 0);
        ext4_mode_set("/mp/", 0755);
        ext4_cache_flush("/mp/");
    }
    return 0;
}

void ext2_unmount(void) {
    if (!mounted) return;
    ext4_cache_flush("/mp/");
    ext4_umount("/mp/");
    mounted = 0;
    mounted_rw = 0;
}

void ext2_flush(void) {
    if (mounted) ext4_cache_flush("/mp/");
}

int ext2_stat(const char *path, int *type, unsigned int *size, unsigned int *mode,
              unsigned int *uid, unsigned int *gid, unsigned int *ino) {
    char p[320];
    mp_path(p, path);
    struct ext4_inode raw;
    uint32_t n = 0;
    int r = ext4_raw_inode_fill(p, &n, &raw);
    if (r != EOK) return -r;
    unsigned int m = raw.mode;
    if ((m & 0xF000) == 0x8000)      *type = EXT2_T_FILE;
    else if ((m & 0xF000) == 0x4000) *type = EXT2_T_DIR;
    else return -ENOENT;                                   /* links, devices, ...: not shown */
    *size = raw.size_lo;
    *mode = m & 07777;
    *ino = n;
    uint32_t u = 0, g = 0;
    ext4_owner_get(p, &u, &g);
    *uid = u;
    *gid = g;
    return 0;
}

int ext2_create_file(const char *path) {
    char p[320];
    mp_path(p, path);
    ext4_file f;
    int r = ext4_fopen(&f, p, "wb");
    if (r != EOK) return -r;
    ext4_fclose(&f);
    ext4_cache_flush("/mp/");
    return 0;
}

int ext2_mkdir(const char *path) {
    char p[320];
    mp_path(p, path);
    int r = ext4_dir_mk(p);
    ext4_cache_flush("/mp/");
    return -r;
}

int ext2_readdir(const char *path, unsigned int index, char *name, int *type, unsigned int *ino) {
    char p[320];
    mp_path(p, path);
    ext4_dir d;
    int r = ext4_dir_open(&d, p);
    if (r != EOK) return -r;
    unsigned int seen = 0;
    int result = 1;
    const ext4_direntry *de;
    while ((de = ext4_dir_entry_next(&d)) != 0) {
        unsigned int n = de->name_length;
        if (n == 0 || de->inode == 0) continue;
        if (n == 1 && de->name[0] == '.') continue;
        if (n == 2 && de->name[0] == '.' && de->name[1] == '.') continue;
        if (seen++ != index) continue;
        for (unsigned int i = 0; i < n && i < 255; i++) name[i] = (char)de->name[i];
        name[n < 255 ? n : 255] = '\0';
        *type = (de->inode_type == EXT4_DE_DIR) ? EXT2_T_DIR : EXT2_T_FILE;
        *ino = de->inode;
        result = 0;
        break;
    }
    ext4_dir_close(&d);
    return result;
}

int ext2_remove(const char *path, int is_dir) {
    char p[320];
    mp_path(p, path);
    int r;
    if (is_dir) {
        char name[256];
        int type;
        unsigned int ino;
        if (ext2_readdir(path, 0, name, &type, &ino) == 0) return -ENOTEMPTY;   /* ext4_dir_rm would delete the contents too */
        r = ext4_dir_rm(p);
    } else {
        r = ext4_fremove(p);
    }
    ext4_cache_flush("/mp/");
    return -r;
}

/* grow a file to `size` by writing zeros at its end (a seek past the end is refused by lwext4) */
static int extend_with_zeros(ext4_file *f, uint64_t size) {
    static const unsigned char zeros[512];
    uint64_t cur = ext4_fsize(f);
    int r = ext4_fseek(f, (int64_t)cur, 0);
    if (r != EOK) return r;
    while (cur < size) {
        size_t chunk = (size - cur > sizeof(zeros)) ? sizeof(zeros) : (size_t)(size - cur);
        size_t w = 0;
        r = ext4_fwrite(f, zeros, chunk, &w);
        if (r != EOK) return r;
        if (w == 0) return ENOSPC;
        cur += w;
    }
    return EOK;
}

int ext2_read(const char *path, unsigned int off, void *buf, unsigned int n) {
    char p[320];
    mp_path(p, path);
    ext4_file f;
    int r = ext4_fopen(&f, p, "rb");
    if (r != EOK) return -r;
    int result = 0;
    if (off < ext4_fsize(&f)) {
        r = ext4_fseek(&f, off, 0);
        size_t got = 0;
        if (r == EOK) r = ext4_fread(&f, buf, n, &got);
        result = (r == EOK) ? (int)got : -r;
    }
    ext4_fclose(&f);
    return result;
}

int ext2_write(const char *path, unsigned int off, const void *buf, unsigned int n) {
    char p[320];
    mp_path(p, path);
    ext4_file f;
    int r = ext4_fopen(&f, p, "r+b");
    if (r != EOK) return -r;
    int result = 0;
    if (off > ext4_fsize(&f)) r = extend_with_zeros(&f, off);
    size_t put = 0;
    if (r == EOK) r = ext4_fseek(&f, off, 0);
    if (r == EOK) r = ext4_fwrite(&f, buf, n, &put);
    result = (r == EOK) ? (int)put : -r;
    ext4_fclose(&f);
    ext4_cache_flush("/mp/");
    return result;
}

int ext2_truncate(const char *path, unsigned int size) {
    char p[320];
    mp_path(p, path);
    ext4_file f;
    int r = ext4_fopen(&f, p, "r+b");
    if (r != EOK) return -r;
    if (size < ext4_fsize(&f)) r = ext4_ftruncate(&f, size);
    else if (size > ext4_fsize(&f)) r = extend_with_zeros(&f, size);
    ext4_fclose(&f);
    ext4_cache_flush("/mp/");
    return -r;
}

int ext2_set_attr(const char *path, unsigned int mode, unsigned int uid, unsigned int gid) {
    char p[320];
    mp_path(p, path);
    int r = ext4_mode_set(p, mode & 07777);
    if (r == EOK) r = ext4_owner_set(p, uid, gid);
    ext4_cache_flush("/mp/");
    return -r;
}

/* the "ext2test" command: show what is on the second disk (read-only if it is not mounted yet) */
void ext2_test(void) {
    int r = register_device();
    if (r == -ENODEV) {
        print("ext2: no second disk found. Start QEMU with 'make run2' (it attaches ext2.img).\n");
        return;
    }
    if (r < 0) { print("ext2: cannot register the device: "); print(err_text(-r)); print("\n"); return; }
    print("ext2: second disk has "); print_dec((unsigned int)(bdev.part_size / 512)); print(" sectors\n");

    int temporary = 0;
    if (!mounted) {
        r = ext4_mount("ext2", "/mp/", true);            /* true = read-only */
        if (r != EOK) { print("ext2: mount failed: "); print(err_text(r)); print("\n"); return; }
        mounted = 1;
        temporary = 1;
    }

    struct ext4_mount_stats st;
    if (ext4_mount_point_stats("/mp/", &st) == EOK) {
        print(mounted_rw ? "ext2: mounted read-write (it is /home). " : "ext2: mounted read-only. ");
        print("block size "); print_dec(st.block_size);
        print(", "); print_dec((unsigned int)st.blocks_count); print(" blocks ("); print_dec((unsigned int)st.free_blocks_count);
        print(" free), "); print_dec(st.inodes_count); print(" inodes\n");
    }

    ext4_dir d;
    if (ext4_dir_open(&d, "/mp/") == EOK) {
        print("ext2: root directory:");
        const ext4_direntry *de;
        while ((de = ext4_dir_entry_next(&d)) != 0) {
            char name[256];
            unsigned int n = de->name_length;
            for (unsigned int i = 0; i < n && i < 255; i++) name[i] = (char)de->name[i];
            name[n < 255 ? n : 255] = '\0';
            if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;
            print(" "); print(name);
            if (de->inode_type == EXT4_DE_DIR) print("/");
        }
        print("\n");
        ext4_dir_close(&d);
    }

    ext4_file f;
    if (ext4_fopen(&f, "/mp/hello.txt", "rb") == EOK) {
        char text[128];
        size_t got = 0;
        if (ext4_fread(&f, text, sizeof(text) - 1, &got) == EOK) {
            text[got] = '\0';
            print("ext2: /hello.txt says: "); print(text);
            if (got == 0 || text[got - 1] != '\n') print("\n");
        }
        ext4_fclose(&f);
    } else {
        print("ext2: (no hello.txt on this disk)\n");
    }

    if (temporary) {
        ext4_umount("/mp/");
        mounted = 0;
    }
    print("ext2test: PASSED\n");
}
