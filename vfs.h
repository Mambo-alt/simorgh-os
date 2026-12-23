#ifndef VFS_H
#define VFS_H

/*
 * Virtual file system: one set of calls (open/read/write/...) on top of
 * any number of file systems. A file system plugs in by filling a
 * vnode_ops table. Paths are absolute ("/etc/x"); there is no current
 * directory yet (it comes with processes).
 */

#define VFS_NAME_MAX   64
#define VFS_PATH_MAX   256
#define VFS_MAX_FD     64          /* per process */
#define VFS_MAX_FILES  256         /* open files in the whole system */
#define VFS_MAX_MOUNTS 8
#define VFS_MAX_FSTYPES 4

#define VFS_FILE 1
#define VFS_DIR  2
#define VFS_CHR  3                 /* character device (console, null, ...) */
#define VFS_PIPE 4

/* open flags (same values as Linux) */
#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_ACCMODE   3
#define O_CREAT     0100
#define O_EXCL      0200
#define O_TRUNC     01000
#define O_APPEND    02000
#define O_DIRECTORY 0200000

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

typedef struct vfs_dirent {
    char         name[VFS_NAME_MAX];
    unsigned int ino;
    int          type;
} vfs_dirent_t;

typedef struct vfs_stat {
    int          type;
    unsigned int size;
    unsigned int ino;
    unsigned int mode;         /* permission bits (07777) */
    unsigned int uid, gid;     /* owner */
} vfs_stat_t;

/* permission bits asked for in vfs_permit(): same numbers as R_OK/W_OK/X_OK */
#define VFS_R 4
#define VFS_W 2
#define VFS_X 1
#define VFS_ISVTX 01000            /* sticky: only the owner may delete (like /tmp) */

struct vnode;
struct mount;

typedef struct vnode_ops {
    int  (*lookup)(struct vnode *dir, const char *name, struct vnode **out);
    int  (*create)(struct vnode *dir, const char *name, int type, struct vnode **out);
    int  (*unlink)(struct vnode *dir, const char *name);   /* file or empty dir */
    int  (*rename)(struct vnode *odir, const char *oname, struct vnode *ndir, const char *nname);   /* optional */
    int  (*read)(struct vnode *v, unsigned int off, void *buf, unsigned int n);
    int  (*write)(struct vnode *v, unsigned int off, const void *buf, unsigned int n);
    int  (*truncate)(struct vnode *v, unsigned int size);
    int  (*readdir)(struct vnode *dir, unsigned int index, vfs_dirent_t *out); /* 0 ok, 1 end */
    void (*release)(struct vnode *v);        /* last open file closed */
    int  (*setattr)(struct vnode *v);        /* optional: owner/mode were changed, write them to disk */
} vnode_ops_t;

typedef struct vnode {
    int                  type;
    unsigned int         size;
    unsigned int         ino;
    int                  refs;      /* open files (managed by the VFS) */
    struct mount        *mount;     /* file system this node belongs to */
    struct mount        *mounted;   /* file system mounted on this directory */
    const vnode_ops_t   *ops;
    void                *priv;
    unsigned int         mode;      /* permission bits, 07777 */
    unsigned int         uid, gid;  /* owner */
} vnode_t;

/* An open file (shared by duplicated descriptors and by fork). */
typedef struct file {
    vnode_t     *v;
    unsigned int off;
    int          flags;
    int          refs;
} file_t;

/* Descriptor table of one process. */
typedef struct fdtable {
    file_t *f[VFS_MAX_FD];
} fdtable_t;

typedef struct fs_type {
    const char *name;
    int  (*mount)(struct mount *m);     /* must set m->root */
    void (*unmount)(struct mount *m);   /* free everything */
} fs_type_t;

typedef struct mount {
    const fs_type_t *type;
    vnode_t         *root;
    vnode_t         *covered;   /* directory this is mounted on (0 for "/") */
    void            *priv;
    int              used;
} mount_t;

int  vfs_register_fs(const fs_type_t *t);
int  vfs_init(void);                           /* mounts tmpfs on "/" */
int  vfs_mount(const char *path, const char *fstype);
int  vfs_umount(const char *path);

int  vfs_open(const char *path, int flags);    /* fd or -errno (new files get mode 0666) */
int  vfs_open_mode(const char *path, int flags, unsigned int mode);   /* mode is for new files, minus the umask */
int  vfs_close(int fd);
int  vfs_read(int fd, void *buf, unsigned int n);
int  vfs_write(int fd, const void *buf, unsigned int n);
int  vfs_lseek(int fd, int off, int whence);
int  vfs_stat(const char *path, vfs_stat_t *st);
int  vfs_fstat(int fd, vfs_stat_t *st);
int  vfs_mkdir(const char *path);              /* new directories get mode 0777 minus the umask */
int  vfs_mkdir_mode(const char *path, unsigned int mode);
int  vfs_chmod(const char *path, unsigned int mode);          /* owner or root */
int  vfs_chown(const char *path, int uid, int gid);           /* root only; -1 = leave as it is */
int  vfs_access(const char *path, int want);                  /* 0 or -errno; want = VFS_R|VFS_W|VFS_X, 0 = exists */
int  vfs_permit(vnode_t *v, int want);                        /* 0 or -EACCES for the current process */
int  vfs_unlink(const char *path);
int  vfs_rename(const char *oldpath, const char *newpath);
int  vfs_rmdir(const char *path);
int  vfs_readdir(int fd, unsigned int index, vfs_dirent_t *out);
int  vfs_dup(int fd);
int  vfs_dup2(int oldfd, int newfd);
int  vfs_pipe(int fds[2]);
int  vfs_resolve(const char *path, vnode_t **out);          /* path -> vnode, no descriptor */
file_t *vfs_get_file(int fd);

/* descriptor tables (the table in use is the current process's) */
extern fdtable_t *proc_fdtable(void);                       /* provided by proc.c */
extern unsigned int proc_uid(void);                         /* who is asking (provided by proc.c) */
extern unsigned int proc_gid(void);
extern unsigned int proc_umask(void);
int  vfs_install(fdtable_t *t, vnode_t *v, int flags, int min_fd);
void vfs_fdtable_clone(fdtable_t *dst, const fdtable_t *src);
void vfs_fdtable_close_all(fdtable_t *t);

/* pipes (pipe.c) and devices (devfs.c) */
int  pipe_create(vnode_t **rd, vnode_t **wr);
extern const fs_type_t devfs_type;
int  devfs_isatty(vnode_t *v);                    /* is this vnode the console? */

void vfs_selftest(void);                       /* 'vfstest' command */

extern const fs_type_t tmpfs_type;

#endif
