#include "vfs.h"
#include "kerrno.h"
#include "heap.h"
#include "screen.h"
#include "fmt.h"
#include "kstring.h"

static mount_t           mounts[VFS_MAX_MOUNTS];
static mount_t          *root_mount = 0;
static const fs_type_t  *fstypes[VFS_MAX_FSTYPES];
static file_t            file_pool[VFS_MAX_FILES];

static int str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

/* ---------- file system types and mounting ---------- */

int vfs_register_fs(const fs_type_t *t) {
    for (int i = 0; i < VFS_MAX_FSTYPES; i++) {
        if (!fstypes[i]) { fstypes[i] = t; return 0; }
    }
    return -ENOMEM;
}

static const fs_type_t *find_fs(const char *name) {
    for (int i = 0; i < VFS_MAX_FSTYPES; i++) {
        if (fstypes[i] && str_eq(fstypes[i]->name, name)) return fstypes[i];
    }
    return 0;
}

static mount_t *alloc_mount(void) {
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (!mounts[i].used) {
            mount_t *m = &mounts[i];
            m->type = 0; m->root = 0; m->covered = 0; m->priv = 0;
            m->used = 1;
            return m;
        }
    }
    return 0;
}

/* ---------- permissions ---------- */

/* May the current process do `want` (VFS_R/VFS_W/VFS_X bits) on this node?
   Root (uid 0) may read and write anything, and run any file that has at
   least one execute bit. Everyone else gets the owner, group or other
   triplet of the mode bits, whichever applies first. */
int vfs_permit(vnode_t *v, int want) {
    unsigned int uid = proc_uid(), gid = proc_gid();
    if (uid == 0) {
        if ((want & VFS_X) && v->type == VFS_FILE && !(v->mode & 0111)) return -EACCES;
        return 0;
    }
    unsigned int m = v->mode;
    unsigned int have;
    if (uid == v->uid)      have = (m >> 6) & 7;
    else if (gid == v->gid) have = (m >> 3) & 7;
    else                    have = m & 7;
    return ((unsigned int)want & ~have) ? -EACCES : 0;
}

/* ---------- path walking ---------- */

/* look up one name inside a directory; handles "." and ".." and mount points */
static int lookup(vnode_t *dir, const char *name, vnode_t **out) {
    vnode_t *v;
    int r;

    if (dir->type != VFS_DIR) return -ENOTDIR;
    r = vfs_permit(dir, VFS_X);                       /* searching a directory needs x */
    if (r < 0) return r;

    if (name[0] == '.' && name[1] == '\0') { *out = dir; return 0; }

    if (name[0] == '.' && name[1] == '.' && name[2] == '\0') {
        /* leaving a mounted file system: continue from the directory it covers */
        while (dir == dir->mount->root && dir->mount->covered) dir = dir->mount->covered;
        if (dir == root_mount->root) { *out = dir; return 0; }
        r = dir->ops->lookup(dir, "..", &v);
        if (r < 0) return r;
        *out = v;
        return 0;
    }

    r = dir->ops->lookup(dir, name, &v);
    if (r < 0) return r;
    while (v->mounted) v = v->mounted->root;
    *out = v;
    return 0;
}

/*
 * Walk an absolute path.
 *  stop_before_last = 0: *out is the node the path names.
 *  stop_before_last = 1: *out is the directory that holds the last name,
 *                        and that name is copied to `last` ("" for "/").
 */
static int walk(const char *path, int stop_before_last, vnode_t **out, char *last) {
    if (!path || path[0] != '/' || !root_mount) return -EINVAL;

    vnode_t *cur = root_mount->root;
    const char *p = path;
    char comp[VFS_NAME_MAX];

    if (last) last[0] = '\0';

    for (;;) {
        while (*p == '/') p++;
        if (*p == '\0') break;

        int n = 0;
        while (p[n] && p[n] != '/') {
            if (n >= VFS_NAME_MAX - 1) return -ENAMETOOLONG;
            comp[n] = p[n];
            n++;
        }
        comp[n] = '\0';
        p += n;

        const char *q = p;
        while (*q == '/') q++;

        if (*q == '\0' && stop_before_last) {
            if (cur->type != VFS_DIR) return -ENOTDIR;
            for (int i = 0; i <= n; i++) last[i] = comp[i];
            break;
        }

        vnode_t *next;
        int r = lookup(cur, comp, &next);
        if (r < 0) return r;
        cur = next;
    }

    *out = cur;
    return 0;
}

static int name_ok(const char *name) {
    if (name[0] == '\0') return 0;
    if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) return 0;
    return 1;
}

int vfs_mount(const char *path, const char *fstype) {
    const fs_type_t *t = find_fs(fstype);
    if (!t) return -ENODEV;
    if (!path || path[0] != '/') return -EINVAL;

    mount_t *m = alloc_mount();
    if (!m) return -ENOMEM;
    m->type = t;

    if (!root_mount) {
        if (!str_eq(path, "/")) { m->used = 0; return -ENOENT; }
        int r = t->mount(m);
        if (r < 0) { m->used = 0; return r; }
        root_mount = m;
        return 0;
    }

    vnode_t *dir;
    int r = walk(path, 0, &dir, 0);
    if (r < 0) { m->used = 0; return r; }
    if (dir->type != VFS_DIR) { m->used = 0; return -ENOTDIR; }
    if (dir == dir->mount->root) { m->used = 0; return -EBUSY; }   /* already a mount point */

    r = t->mount(m);
    if (r < 0) { m->used = 0; return r; }
    m->covered = dir;
    dir->mounted = m;
    return 0;
}

int vfs_umount(const char *path) {
    vnode_t *v;
    int r = walk(path, 0, &v, 0);
    if (r < 0) return r;

    mount_t *m = v->mount;
    if (v != m->root || !m->covered) return -EINVAL;   /* not a mount point, or "/" */

    for (int i = 0; i < VFS_MAX_FILES; i++) {
        if (file_pool[i].refs > 0 && file_pool[i].v->mount == m) return -EBUSY;
    }
    for (int i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (mounts[i].used && mounts[i].covered && mounts[i].covered->mount == m) return -EBUSY;
    }

    m->covered->mounted = 0;
    m->type->unmount(m);
    m->used = 0;
    return 0;
}

int vfs_init(void) {
    int r = vfs_register_fs(&tmpfs_type);
    if (r < 0) return r;
    r = vfs_register_fs(&devfs_type);
    if (r < 0) return r;
    return vfs_mount("/", "tmpfs");
}

/* ---------- open files and descriptors ---------- */

static file_t *file_alloc(vnode_t *v, int flags) {
    for (int i = 0; i < VFS_MAX_FILES; i++) {
        if (file_pool[i].refs == 0) {
            file_pool[i].v = v;
            file_pool[i].off = 0;
            file_pool[i].flags = flags;
            file_pool[i].refs = 1;
            v->refs++;
            return &file_pool[i];
        }
    }
    return 0;
}

static void file_unref(file_t *f) {
    if (--f->refs > 0) return;
    vnode_t *v = f->v;
    f->v = 0;
    if (--v->refs == 0 && v->ops->release) v->ops->release(v);
}

int vfs_install(fdtable_t *t, vnode_t *v, int flags, int min_fd) {
    int fd = -1;
    for (int i = min_fd; i < VFS_MAX_FD; i++) {
        if (!t->f[i]) { fd = i; break; }
    }
    if (fd < 0) return -EMFILE;
    file_t *f = file_alloc(v, flags);
    if (!f) return -ENFILE;
    t->f[fd] = f;
    return fd;
}

file_t *vfs_get_file(int fd) {
    fdtable_t *t = proc_fdtable();
    if (fd < 0 || fd >= VFS_MAX_FD) return 0;
    return t->f[fd];
}

void vfs_fdtable_clone(fdtable_t *dst, const fdtable_t *src) {
    for (int i = 0; i < VFS_MAX_FD; i++) {
        dst->f[i] = src->f[i];
        if (dst->f[i]) dst->f[i]->refs++;
    }
}

void vfs_fdtable_close_all(fdtable_t *t) {
    for (int i = 0; i < VFS_MAX_FD; i++) {
        if (t->f[i]) { file_unref(t->f[i]); t->f[i] = 0; }
    }
}

int vfs_resolve(const char *path, vnode_t **out) {
    return walk(path, 0, out, 0);
}

int vfs_open_mode(const char *path, int flags, unsigned int mode) {
    int acc = flags & O_ACCMODE;
    if (acc == 3) return -EINVAL;

    vnode_t *dir, *v;
    char last[VFS_NAME_MAX];
    int r = walk(path, 1, &dir, last);
    if (r < 0) return r;

    if (last[0] == '\0') {
        v = dir;                                   /* path was "/" */
    } else {
        r = lookup(dir, last, &v);
        if (r == -ENOENT && (flags & O_CREAT)) {
            if (!name_ok(last)) return -EINVAL;
            r = vfs_permit(dir, VFS_W | VFS_X);    /* creating needs write+search on the directory */
            if (r < 0) return r;
            r = dir->ops->create(dir, last, VFS_FILE, &v);
            if (r < 0) return r;
            v->mode = mode & ~proc_umask() & 0777;
            v->uid  = proc_uid();
            v->gid  = proc_gid();
            if (v->ops->setattr) v->ops->setattr(v);       /* persistent file systems store the owner */
        } else if (r < 0) {
            return r;
        } else if ((flags & O_CREAT) && (flags & O_EXCL)) {
            return -EEXIST;
        }
    }

    if (v->type == VFS_DIR) {
        if (acc != O_RDONLY || (flags & O_TRUNC)) return -EISDIR;
    } else if (flags & O_DIRECTORY) {
        return -ENOTDIR;
    }

    int want = (acc == O_RDONLY) ? VFS_R : (acc == O_WRONLY) ? VFS_W : (VFS_R | VFS_W);
    if ((flags & O_TRUNC) && acc != O_RDONLY) want |= VFS_W;
    r = vfs_permit(v, want);
    if (r < 0) return r;

    int fd = vfs_install(proc_fdtable(), v, flags, 0);
    if (fd < 0) return fd;

    if ((flags & O_TRUNC) && acc != O_RDONLY && v->type == VFS_FILE) {
        r = v->ops->truncate(v, 0);
        if (r < 0) { vfs_close(fd); return r; }
    }
    return fd;
}

int vfs_open(const char *path, int flags) {
    return vfs_open_mode(path, flags, 0666);
}

int vfs_close(int fd) {
    fdtable_t *t = proc_fdtable();
    if (fd < 0 || fd >= VFS_MAX_FD || !t->f[fd]) return -EBADF;
    file_t *f = t->f[fd];
    t->f[fd] = 0;
    file_unref(f);
    return 0;
}

int vfs_dup(int fd) {
    fdtable_t *t = proc_fdtable();
    file_t *f = vfs_get_file(fd);
    if (!f) return -EBADF;
    for (int i = 0; i < VFS_MAX_FD; i++) {
        if (!t->f[i]) { t->f[i] = f; f->refs++; return i; }
    }
    return -EMFILE;
}

int vfs_dup2(int oldfd, int newfd) {
    fdtable_t *t = proc_fdtable();
    file_t *f = vfs_get_file(oldfd);
    if (!f) return -EBADF;
    if (newfd < 0 || newfd >= VFS_MAX_FD) return -EBADF;
    if (oldfd == newfd) return newfd;
    if (t->f[newfd]) file_unref(t->f[newfd]);
    t->f[newfd] = f;
    f->refs++;
    return newfd;
}

int vfs_pipe(int fds[2]) {
    vnode_t *rd, *wr;
    int r = pipe_create(&rd, &wr);
    if (r < 0) return r;
    fdtable_t *t = proc_fdtable();
    int a = vfs_install(t, rd, O_RDONLY, 0);
    if (a < 0) { rd->ops->release(rd); wr->ops->release(wr); return a; }
    int b = vfs_install(t, wr, O_WRONLY, 0);
    if (b < 0) { vfs_close(a); wr->ops->release(wr); return b; }
    fds[0] = a;
    fds[1] = b;
    return 0;
}

int vfs_read(int fd, void *buf, unsigned int n) {
    file_t *f = vfs_get_file(fd);
    if (!f) return -EBADF;
    if ((f->flags & O_ACCMODE) == O_WRONLY) return -EBADF;
    if (f->v->type == VFS_DIR) return -EISDIR;
    if (n > 0x7FFFFFFFu) n = 0x7FFFFFFFu;
    int r = f->v->ops->read(f->v, f->off, buf, n);
    if (r > 0) f->off += (unsigned int)r;
    return r;
}

int vfs_write(int fd, const void *buf, unsigned int n) {
    file_t *f = vfs_get_file(fd);
    if (!f) return -EBADF;
    if ((f->flags & O_ACCMODE) == O_RDONLY) return -EBADF;
    if (f->v->type == VFS_DIR) return -EISDIR;
    if (n > 0x7FFFFFFFu) n = 0x7FFFFFFFu;
    if (f->flags & O_APPEND) f->off = f->v->size;
    int r = f->v->ops->write(f->v, f->off, buf, n);
    if (r > 0) f->off += (unsigned int)r;
    return r;
}

int vfs_lseek(int fd, int off, int whence) {
    file_t *f = vfs_get_file(fd);
    if (!f) return -EBADF;
    if (f->v->type == VFS_PIPE) return -ESPIPE;
    if (f->v->type == VFS_CHR) return 0;
    long long base;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = f->off;
    else if (whence == SEEK_END) base = f->v->size;
    else return -EINVAL;
    long long pos = base + off;
    if (pos < 0 || pos > 0x7FFFFFFFLL) return -EINVAL;
    f->off = (unsigned int)pos;
    return (int)pos;
}

static void fill_stat(vnode_t *v, vfs_stat_t *st) {
    st->type = v->type;
    st->size = v->size;
    st->ino  = v->ino;
    st->mode = v->mode;
    st->uid  = v->uid;
    st->gid  = v->gid;
    if (v->type == VFS_PIPE) st->mode = 0600;
}

int vfs_stat(const char *path, vfs_stat_t *st) {
    vnode_t *v;
    int r = walk(path, 0, &v, 0);
    if (r < 0) return r;
    fill_stat(v, st);
    return 0;
}

int vfs_fstat(int fd, vfs_stat_t *st) {
    file_t *f = vfs_get_file(fd);
    if (!f) return -EBADF;
    fill_stat(f->v, st);
    return 0;
}

int vfs_readdir(int fd, unsigned int index, vfs_dirent_t *out) {
    file_t *f = vfs_get_file(fd);
    if (!f) return -EBADF;
    vnode_t *d = f->v;
    if (d->type != VFS_DIR) return -ENOTDIR;

    if (index < 2) {
        out->name[0] = '.';
        out->name[1] = (index == 1) ? '.' : '\0';
        out->name[2] = '\0';
        out->ino = d->ino;
        out->type = VFS_DIR;
        return 0;
    }
    return d->ops->readdir(d, index - 2, out);
}

/* ---------- create and remove ---------- */

int vfs_mkdir_mode(const char *path, unsigned int mode) {
    vnode_t *dir, *v;
    char last[VFS_NAME_MAX];
    int r = walk(path, 1, &dir, last);
    if (r < 0) return r;
    if (last[0] == '\0') return -EEXIST;                 /* "/" */
    if (lookup(dir, last, &v) == 0) return -EEXIST;
    if (!name_ok(last)) return -EINVAL;
    r = vfs_permit(dir, VFS_W | VFS_X);
    if (r < 0) return r;
    r = dir->ops->create(dir, last, VFS_DIR, &v);
    if (r < 0) return r;
    v->mode = mode & ~proc_umask() & 0777;
    v->uid  = proc_uid();
    v->gid  = proc_gid();
    if (v->ops->setattr) v->ops->setattr(v);
    return 0;
}

int vfs_mkdir(const char *path) {
    return vfs_mkdir_mode(path, 0777);
}

static int remove_entry(const char *path, int want_dir) {
    vnode_t *dir, *v;
    char last[VFS_NAME_MAX];
    int r = walk(path, 1, &dir, last);
    if (r < 0) return r;
    if (last[0] == '\0') return -EBUSY;                  /* "/" */
    if (!name_ok(last)) return -EINVAL;
    r = lookup(dir, last, &v);
    if (r < 0) return r;

    if (want_dir) {
        if (v->type != VFS_DIR) return -ENOTDIR;
        if (v == v->mount->root) return -EBUSY;          /* a mount point */
    } else if (v->type == VFS_DIR) {
        return -EISDIR;
    }

    r = vfs_permit(dir, VFS_W | VFS_X);               /* deleting is a change to the directory */
    if (r < 0) return r;
    if ((dir->mode & VFS_ISVTX) && proc_uid() != 0 &&
        proc_uid() != v->uid && proc_uid() != dir->uid) return -EACCES;   /* sticky directory */

    return dir->ops->unlink(dir, last);
}

int vfs_unlink(const char *path) { return remove_entry(path, 0); }
int vfs_rmdir(const char *path)  { return remove_entry(path, 1); }

int vfs_rename(const char *oldpath, const char *newpath) {
    vnode_t *odir, *ndir, *v, *t;
    char oname[VFS_NAME_MAX], nname[VFS_NAME_MAX];
    int r = walk(oldpath, 1, &odir, oname);
    if (r < 0) return r;
    r = walk(newpath, 1, &ndir, nname);
    if (r < 0) return r;
    if (oname[0] == '\0' || nname[0] == '\0') return -EBUSY;      /* "/" */
    if (!name_ok(oname) || !name_ok(nname)) return -EINVAL;
    r = lookup(odir, oname, &v);
    if (r < 0) return r;
    if (v == v->mount->root) return -EBUSY;                      /* a mount point */
    if (odir->mount != ndir->mount) return -EXDEV;               /* only inside one file system */
    if (!odir->ops->rename) return -ENOSYS;
    if (lookup(ndir, nname, &t) == 0) return -EEXIST;            /* no overwrite for now */

    r = vfs_permit(odir, VFS_W | VFS_X);
    if (r < 0) return r;
    r = vfs_permit(ndir, VFS_W | VFS_X);
    if (r < 0) return r;
    if ((odir->mode & VFS_ISVTX) && proc_uid() != 0 &&
        proc_uid() != v->uid && proc_uid() != odir->uid) return -EACCES;

    return odir->ops->rename(odir, oname, ndir, nname);
}

int vfs_chmod(const char *path, unsigned int mode) {
    vnode_t *v;
    int r = walk(path, 0, &v, 0);
    if (r < 0) return r;
    if (proc_uid() != 0 && proc_uid() != v->uid) return -EPERM;
    v->mode = mode & 07777;
    if (v->ops->setattr) return v->ops->setattr(v);
    return 0;
}

int vfs_chown(const char *path, int uid, int gid) {
    vnode_t *v;
    int r = walk(path, 0, &v, 0);
    if (r < 0) return r;
    if (proc_uid() != 0) return -EPERM;                 /* only root gives files away */
    if (uid >= 0) v->uid = (unsigned int)uid;
    if (gid >= 0) v->gid = (unsigned int)gid;
    if (v->ops->setattr) return v->ops->setattr(v);
    return 0;
}

int vfs_access(const char *path, int want) {
    vnode_t *v;
    int r = walk(path, 0, &v, 0);
    if (r < 0) return r;
    return want ? vfs_permit(v, want) : 0;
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

static int bytes_eq(const void *a, const void *b, unsigned int n) {
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (unsigned int i = 0; i < n; i++) if (x[i] != y[i]) return 0;
    return 1;
}

static int put(const char *path, const char *text, int flags) {
    int fd = vfs_open(path, flags);
    if (fd < 0) return fd;
    unsigned int n = 0;
    while (text[n]) n++;
    int r = vfs_write(fd, text, n);
    vfs_close(fd);
    return r;
}

void vfs_selftest(void) {
    fail_count = 0;
    unsigned int heap0 = heap_used_bytes();
    char buf[64];
    vfs_stat_t st, st2;
    vfs_dirent_t de;
    int fd, r;

    print("VFS self-test:\n");

    check(vfs_mkdir("/vt") == 0, "mkdir /vt");
    check(vfs_mkdir("/vt") == -EEXIST, "mkdir twice gives EEXIST");
    check(vfs_mkdir("/vt/a/b") == -ENOENT, "mkdir with missing parent gives ENOENT");
    check(vfs_mkdir("/vt/a") == 0 && vfs_mkdir("/vt/a/b") == 0, "nested mkdir");

    fd = vfs_open("/vt/a/b/f.txt", O_CREAT | O_RDWR);
    check(fd >= 0, "create file");
    check(vfs_write(fd, "hello world", 11) == 11, "write 11 bytes");
    check(vfs_lseek(fd, 0, SEEK_SET) == 0, "lseek to start");
    r = vfs_read(fd, buf, 32);
    check(r == 11 && bytes_eq(buf, "hello world", 11), "read back the same bytes");
    check(vfs_lseek(fd, -5, SEEK_END) == 6 && vfs_read(fd, buf, 5) == 5 &&
          bytes_eq(buf, "world", 5), "lseek from end");
    check(vfs_lseek(fd, -1, SEEK_SET) == -EINVAL, "negative offset gives EINVAL");
    check(vfs_close(fd) == 0 && vfs_close(fd) == -EBADF, "close, then EBADF");

    fd = vfs_open("/vt/a/b/f.txt", O_RDONLY);
    check(vfs_write(fd, "x", 1) == -EBADF, "write on read-only fd gives EBADF");
    vfs_close(fd);

    check(vfs_open("/vt/a/b/f.txt", O_CREAT | O_EXCL | O_WRONLY) == -EEXIST, "O_EXCL gives EEXIST");
    check(vfs_open("/vt/nope", O_RDONLY) == -ENOENT, "missing file gives ENOENT");
    check(vfs_open("/vt/a", O_WRONLY) == -EISDIR, "write-open a directory gives EISDIR");
    check(vfs_open("/vt/a/b/f.txt/x", O_RDONLY) == -ENOTDIR, "path through a file gives ENOTDIR");
    check(vfs_open("relative", O_RDONLY) == -EINVAL, "relative path gives EINVAL");
    {
        char longp[100];
        longp[0] = '/';
        for (int i = 1; i < 90; i++) longp[i] = 'n';
        longp[90] = '\0';
        check(vfs_open(longp, O_RDONLY) == -ENAMETOOLONG, "long name gives ENAMETOOLONG");
    }

    check(put("/vt/a/b/f.txt", "!", O_WRONLY | O_APPEND) == 1 &&
          vfs_stat("/vt/a/b/f.txt", &st) == 0 && st.size == 12, "O_APPEND adds at the end");
    check(put("/vt/a/b/f.txt", "new", O_WRONLY | O_TRUNC) == 3 &&
          vfs_stat("/vt/a/b/f.txt", &st) == 0 && st.size == 3, "O_TRUNC empties the file");

    fd = vfs_open("/vt/a/b/f.txt", O_RDWR | O_TRUNC);
    vfs_lseek(fd, 10, SEEK_SET);
    vfs_write(fd, "Z", 1);
    vfs_lseek(fd, 0, SEEK_SET);
    r = vfs_read(fd, buf, 32);
    {
        int zeros = 1;
        for (int i = 0; i < 10; i++) if (buf[i] != 0) zeros = 0;
        check(r == 11 && zeros && buf[10] == 'Z', "gap before a far write reads as zeros");
    }
    vfs_close(fd);

    fd = vfs_open("/vt/a/b", O_RDONLY);
    r = 0;
    while (vfs_readdir(fd, (unsigned int)r, &de) == 0) r++;
    check(r == 3, "readdir lists ., .. and f.txt");
    vfs_readdir(fd, 2, &de);
    check(de.name[0] == 'f' && de.type == VFS_FILE, "readdir entry is f.txt");
    vfs_close(fd);

    check(vfs_rmdir("/vt/a") == -ENOTEMPTY, "rmdir of non-empty dir gives ENOTEMPTY");
    check(vfs_unlink("/vt/a") == -EISDIR, "unlink of a directory gives EISDIR");
    check(vfs_rmdir("/vt/a/b/f.txt") == -ENOTDIR, "rmdir of a file gives ENOTDIR");

    check(vfs_stat("/vt/a/../a/./b", &st) == 0 && st.type == VFS_DIR, ". and .. in paths");
    check(vfs_stat("/../vt", &st) == 0 && vfs_stat("/vt/", &st2) == 0 && st.ino == st2.ino,
          ".. at the root stays at the root");

    fd = vfs_open("/vt/keep", O_CREAT | O_RDWR);
    vfs_write(fd, "keep", 4);
    check(vfs_unlink("/vt/keep") == 0 && vfs_stat("/vt/keep", &st) == -ENOENT, "unlink an open file");
    vfs_lseek(fd, 0, SEEK_SET);
    check(vfs_read(fd, buf, 4) == 4 && bytes_eq(buf, "keep", 4), "open file stays readable after unlink");
    vfs_close(fd);

    {
        unsigned char chunk[1000];
        int ok = 1;
        fd = vfs_open("/vt/big", O_CREAT | O_RDWR);
        for (int i = 0; i < 100; i++) {
            for (int j = 0; j < 1000; j++) chunk[j] = (unsigned char)(i + j);
            if (vfs_write(fd, chunk, 1000) != 1000) ok = 0;
        }
        vfs_lseek(fd, 0, SEEK_SET);
        for (int i = 0; i < 100 && ok; i++) {
            if (vfs_read(fd, chunk, 1000) != 1000) { ok = 0; break; }
            for (int j = 0; j < 1000; j++) if (chunk[j] != (unsigned char)(i + j)) ok = 0;
        }
        check(ok && vfs_fstat(fd, &st) == 0 && st.size == 100000, "100 KB file written and verified");
        vfs_close(fd);
        check(vfs_unlink("/vt/big") == 0, "delete big file");
    }

    check(vfs_mkdir("/vt/m") == 0 && vfs_mount("/vt/m", "tmpfs") == 0, "mount tmpfs on /vt/m");
    check(vfs_mount("/vt/m", "tmpfs") == -EBUSY, "mounting twice gives EBUSY");
    check(vfs_mount("/vt/a", "nofs") == -ENODEV, "unknown file system gives ENODEV");
    fd = vfs_open("/vt/m/x", O_CREAT | O_RDWR);
    check(fd >= 0 && put("/vt/m/x", "in mount", O_WRONLY) == 8, "file inside the mount");
    {
        int a = vfs_stat("/vt/m/..", &st), b = vfs_stat("/vt", &st2);
        check(a == 0 && b == 0 && st.ino == st2.ino, ".. leaves the mount to the parent");
    }
    check(vfs_rmdir("/vt/m") == -EBUSY, "rmdir of a mount point gives EBUSY");
    check(vfs_umount("/vt/m") == -EBUSY, "umount with an open file gives EBUSY");
    vfs_close(fd);
    check(vfs_umount("/vt/m") == 0, "umount");
    check(vfs_stat("/vt/m/x", &st) == -ENOENT, "mounted files are gone after umount");
    check(vfs_umount("/vt") == -EINVAL, "umount of a normal directory gives EINVAL");

    {
        int opened = 0, fds_[VFS_MAX_FD + 1];
        for (int i = 0; i < VFS_MAX_FD + 1; i++) {
            fds_[i] = vfs_open("/vt/a/b/f.txt", O_RDONLY);
            if (fds_[i] >= 0) opened++;
        }
        check(opened == VFS_MAX_FD && fds_[VFS_MAX_FD] == -EMFILE, "too many open files gives EMFILE");
        for (int i = 0; i < VFS_MAX_FD + 1; i++) if (fds_[i] >= 0) vfs_close(fds_[i]);
    }

    check(vfs_unlink("/vt/a/b/f.txt") == 0 && vfs_rmdir("/vt/a/b") == 0 &&
          vfs_rmdir("/vt/a") == 0 && vfs_rmdir("/vt/m") == 0 && vfs_rmdir("/vt") == 0,
          "cleanup");
    check(heap_used_bytes() == heap0, "no memory leaked");

    print(fail_count ? "VFS self-test: FAILED\n" : "VFS self-test: PASSED\n");
}
