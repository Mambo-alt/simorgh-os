#include "initrd.h"

int ext2vfs_init(void);
#include "vfs.h"
#include "users.h"
#include "screen.h"
#include "kstring.h"

#define EXTERN_PROG(n) extern const unsigned char initrd_##n##_start[], initrd_##n##_end[];
EXTERN_PROG(hello) EXTERN_PROG(forktest) EXTERN_PROG(exectest) EXTERN_PROG(pipetest)
EXTERN_PROG(memuser) EXTERN_PROG(spin) EXTERN_PROG(crash) EXTERN_PROG(catline)
EXTERN_PROG(ls) EXTERN_PROG(cat)

#define PROG(n) { #n, initrd_##n##_start, initrd_##n##_end }

static const struct {
    const char          *name;
    const unsigned char *start, *end;
} programs[] = {
    PROG(hello), PROG(forktest), PROG(exectest), PROG(pipetest), PROG(memuser),
    PROG(spin), PROG(crash), PROG(catline), PROG(ls), PROG(cat),
};

static int write_file(const char *path, const void *data, unsigned int n, unsigned int mode) {
    int fd = vfs_open_mode(path, O_CREAT | O_WRONLY | O_TRUNC, mode);
    if (fd < 0) return fd;
    int r = vfs_write(fd, data, n);
    vfs_close(fd);
    return r < 0 ? r : 0;
}

static unsigned int append(char *buf, unsigned int pos, unsigned int cap, const char *s) {
    while (*s && pos + 1 < cap) buf[pos++] = *s++;
    return pos;
}

static unsigned int append_num(char *buf, unsigned int pos, unsigned int cap, unsigned int v) {
    char t[12];
    int i = 11;
    t[i] = 0;
    do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    return append(buf, pos, cap, t + i);
}

void initrd_write_passwd(void) {
    static char pw[1024], gr[512];
    unsigned int p = 0, g = 0;

    p = append(pw, p, sizeof(pw), "admin:x:0:0:Simorgh admin:/root:/bin/sh\n");
    g = append(gr, g, sizeof(gr), "admin:x:0:\n");
    for (int i = 0; i < users_count(); i++) {
        const char *name = users_name(i);
        unsigned int uid = (unsigned int)users_uid(name);
        p = append(pw, p, sizeof(pw), name);
        p = append(pw, p, sizeof(pw), ":x:");
        p = append_num(pw, p, sizeof(pw), uid);
        p = append(pw, p, sizeof(pw), ":");
        p = append_num(pw, p, sizeof(pw), uid);
        p = append(pw, p, sizeof(pw), "::/home/");
        p = append(pw, p, sizeof(pw), name);
        p = append(pw, p, sizeof(pw), ":/bin/sh\n");
        g = append(gr, g, sizeof(gr), name);
        g = append(gr, g, sizeof(gr), ":x:");
        g = append_num(gr, g, sizeof(gr), uid);
        g = append(gr, g, sizeof(gr), ":\n");
    }
    g = append(gr, g, sizeof(gr), "sudo:x:27:admin");
    for (int i = 0; i < users_count(); i++) {
        if (!users_can_sudo(users_name(i))) continue;
        g = append(gr, g, sizeof(gr), ",");
        g = append(gr, g, sizeof(gr), users_name(i));
    }
    g = append(gr, g, sizeof(gr), "\n");
    write_file("/etc/passwd", pw, p, 0644);
    write_file("/etc/group", gr, g, 0644);
}

int initrd_make_home(const char *user) {
    char path[VFS_PATH_MAX] = "/home/";
    unsigned int n = 6;
    for (const char *c = user; *c && n < sizeof(path) - 1; c++) path[n++] = *c;
    path[n] = 0;

    vfs_stat_t st;
    if (vfs_stat(path, &st) == 0) return 0;               /* already there */
    int r = vfs_mkdir_mode(path, 0700);                   /* private: only the owner gets in */
    if (r < 0) return r;
    int uid = users_uid(user);
    vfs_chown(path, uid, uid);
    return 0;
}

void initrd_init(void) {
    vfs_mkdir_mode("/bin", 0755);
    vfs_mkdir_mode("/etc", 0755);
    vfs_mkdir_mode("/tmp", 0777);
    vfs_chmod("/tmp", 01777);                  /* everyone may create files; only the owner may delete them */
    vfs_mkdir_mode("/home", 0755);
    ext2vfs_init();                            /* the second disk (ext2), if there is one, becomes /home */
    vfs_mkdir_mode("/root", 0700);             /* the admin's own directory */
    vfs_mkdir_mode("/dev", 0755);
    if (vfs_mount("/dev", "devfs") != 0) print("initrd: could not mount /dev\n");

    for (unsigned int i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        char path[32] = "/bin/";
        strlen(path);
        unsigned int n = 5;
        for (const char *c = programs[i].name; *c; c++) path[n++] = *c;
        path[n] = 0;
        write_file(path, programs[i].start, (unsigned int)(programs[i].end - programs[i].start), 0755);
    }

    static const char motd[] = "Welcome to Simorgh. This file lives in /etc/motd.\n";
    write_file("/etc/motd", motd, sizeof(motd) - 1, 0644);
    initrd_write_passwd();
    for (int i = 0; i < users_count(); i++) initrd_make_home(users_name(i));   /* users survive reboots, /home does not (RAM) */
}
