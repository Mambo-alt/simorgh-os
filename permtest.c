/* permtest: checks the file permission rules of the VFS and of SimorghFS.
   It runs as admin and temporarily takes the rights of other uids. */

#include "screen.h"
#include "vfs.h"
#include "fs.h"
#include "proc.h"
#include "kerrno.h"
#include "kstring.h"
#include "fmt.h"

static int failures;
static int total;

static void check(int ok, const char *what) {
    total++;
    if (!ok) failures++;
    print(ok ? "[PASS] " : "[FAIL] ");
    print(what);
    print("\n");
}

static void as(int uid) {
    current->uid = uid;
    current->gid = uid;
}

static int mode_of(const char *path) {
    vfs_stat_t st;
    int r = vfs_stat(path, &st);
    if (r != 0) return r;                       /* the error code, e.g. -EACCES */
    return (int)st.mode;
}

static int can_open(const char *path, int flags) {
    int fd = vfs_open(path, flags);
    if (fd >= 0) { vfs_close(fd); return 0; }
    return fd;
}

static void vfs_tests(void) {
    /* /home/_pt belongs to uid 1000; at first only the owner may enter */
    vfs_mkdir_mode("/home/_pt", 0755);
    vfs_chown("/home/_pt", 1000, 1000);
    vfs_chmod("/home/_pt", 0700);

    as(1000);
    int fd = vfs_open_mode("/home/_pt/a", O_CREAT | O_WRONLY, 0666);
    check(fd >= 0, "owner can create a file in their private directory");
    if (fd >= 0) vfs_close(fd);
    check(mode_of("/home/_pt/a") == 0644, "new file gets 0666 minus umask 022 = 0644");

    as(1001);
    check(can_open("/home/_pt/a", O_RDONLY) == -EACCES, "another user cannot enter a 0700 directory");
    check(mode_of("/home/_pt/a") == -EACCES, "...not even to look at what is inside");

    as(1000);
    vfs_chmod("/home/_pt", 0755);
    as(1001);
    check(can_open("/home/_pt/a", O_RDONLY) == 0, "others can read a 0644 file in a 0755 directory");
    check(can_open("/home/_pt/a", O_WRONLY) == -EACCES, "others cannot write a 0644 file");
    check(can_open("/home/_pt/b", O_CREAT | O_WRONLY) == -EACCES, "others cannot create files in a 0755 directory");
    check(vfs_unlink("/home/_pt/a") == -EACCES, "others cannot delete files from a 0755 directory");
    check(vfs_chmod("/home/_pt/a", 0777) == -EPERM, "chmod by a non-owner is refused");
    check(vfs_chown("/home/_pt/a", 1001, 1001) == -EPERM, "chown by a non-root user is refused");

    as(1000);
    check(vfs_chown("/home/_pt/a", 1000, 1000) == -EPERM, "even the owner cannot chown (only root gives files away)");
    check(vfs_chmod("/home/_pt/a", 0600) == 0, "the owner can chmod");
    as(1001);
    check(can_open("/home/_pt/a", O_RDONLY) == -EACCES, "a 0600 file is private");
    as(0);
    check(can_open("/home/_pt/a", O_RDWR) == 0, "root can read and write anything");
    check(vfs_chown("/home/_pt/a", 1001, 1001) == 0, "root can chown");
    as(1001);
    check(can_open("/home/_pt/a", O_RDWR) == 0, "the new owner now has access");
    as(1000);
    check(can_open("/home/_pt/a", O_RDONLY) == -EACCES, "the old owner is locked out");

    /* execute bit */
    as(0);
    check(vfs_access("/home/_pt/a", VFS_X) == -EACCES, "a file without any x bit cannot be run, not even by root");
    vfs_chmod("/home/_pt/a", 0755);
    as(1000);
    check(vfs_access("/home/_pt/a", VFS_X) == 0, "with x bits it can be run by others");

    /* umask */
    int old = current->umask;
    current->umask = 077;
    as(1000);
    vfs_chmod("/home/_pt", 0777);
    fd = vfs_open_mode("/home/_pt/c", O_CREAT | O_WRONLY, 0666);
    if (fd >= 0) vfs_close(fd);
    check(mode_of("/home/_pt/c") == 0600, "umask 077 makes new files 0600");
    current->umask = old;

    /* directory needs r to list and x to enter */
    as(0);
    vfs_chmod("/home/_pt", 0711);
    as(1001);
    check(can_open("/home/_pt", O_RDONLY) == -EACCES, "listing a directory needs r");
    check(mode_of("/home/_pt/c") == 0600, "entering it by name only needs x");

    /* sticky /tmp */
    as(1000);
    fd = vfs_open_mode("/tmp/_pt_f", O_CREAT | O_WRONLY, 0666);
    if (fd >= 0) vfs_close(fd);
    as(1001);
    check(vfs_unlink("/tmp/_pt_f") == -EACCES, "/tmp is sticky: you cannot delete somebody else's file");
    as(1000);
    check(vfs_unlink("/tmp/_pt_f") == 0, "...but the owner can");

    /* devices and private places */
    as(1000);
    check(can_open("/dev/console", O_RDWR) == 0, "everybody may use /dev/console");
    check(can_open("/root", O_RDONLY) == -EACCES, "/root is private to admin");

    as(0);
    vfs_unlink("/home/_pt/a");
    vfs_unlink("/home/_pt/c");
    vfs_rmdir("/home/_pt");
}

static void fs_tests(void) {
    if (fs_status() != FS_STATE_OK) {
        print("[SKIP] SimorghFS is not usable, its permission tests are skipped\n");
        return;
    }
    unsigned char data[4] = { 'o', 'k', '!', '\n' };
    unsigned char buf[16];
    unsigned int size;

    as(0);
    fs_chdir("/");
    fs_delete("_pt1.txt");
    fs_delete("_ptd");

    as(1000);
    check(fs_create("_pt1.txt") == FS_OK && fs_write("_pt1.txt", data, 4) == FS_OK, "SimorghFS: a user can create and write a file");
    as(1001);
    check(fs_read("_pt1.txt", buf, sizeof(buf), &size) == FS_OK, "SimorghFS: others can read a 0644 file");
    check(fs_write("_pt1.txt", data, 4) == FS_ERR_PERM, "SimorghFS: others cannot write it");
    check(fs_delete("_pt1.txt") == FS_ERR_PERM, "SimorghFS: others cannot delete it (the top directory is sticky)");
    check(fs_chmod("_pt1.txt", 0777) == FS_ERR_PERM, "SimorghFS: chmod by a non-owner is refused");
    as(1000);
    check(fs_chmod("_pt1.txt", 0600) == FS_OK, "SimorghFS: the owner can chmod");
    as(1001);
    check(fs_read("_pt1.txt", buf, sizeof(buf), &size) == FS_ERR_PERM, "SimorghFS: a 0600 file is private");
    check(fs_chown("_pt1.txt", 1001) == FS_ERR_PERM, "SimorghFS: chown by a non-root user is refused");
    as(0);
    check(fs_read("_pt1.txt", buf, sizeof(buf), &size) == FS_OK, "SimorghFS: root can read anything");
    check(fs_chown("_pt1.txt", 1001) == FS_OK, "SimorghFS: root can chown");
    as(1001);
    check(fs_read("_pt1.txt", buf, sizeof(buf), &size) == FS_OK, "SimorghFS: the new owner can read it");
    as(1000);
    check(fs_read("_pt1.txt", buf, sizeof(buf), &size) == FS_ERR_PERM, "SimorghFS: the old owner cannot");
    as(1001);
    check(fs_delete("_pt1.txt") == FS_OK, "SimorghFS: the owner can delete");

    as(1000);
    fs_mkdir("_ptd");
    fs_chmod("_ptd", 0755);
    as(1001);
    check(fs_chdir("_ptd") == FS_OK, "SimorghFS: others can enter a 0755 directory");
    check(fs_create("x.txt") == FS_ERR_PERM, "SimorghFS: ...but not create files in it");
    fs_chdir("/");
    as(1000);
    fs_chmod("_ptd", 0700);
    as(1001);
    check(fs_chdir("_ptd") == FS_ERR_PERM, "SimorghFS: a 0700 directory keeps others out");

    as(0);
    fs_chdir("/");
    fs_delete("_pt1.txt");
    fs_delete("_ptd");
}

void perm_selftest(void) {
    int uid = current->uid, gid = current->gid;
    failures = 0;
    total = 0;
    vfs_tests();
    fs_tests();
    current->uid = uid;
    current->gid = gid;
    print(failures ? "permtest: FAILED (" : "permtest: PASSED (");
    print_dec((unsigned int)(total - failures)); print("/"); print_dec((unsigned int)total); print(" checks)\n");
}
