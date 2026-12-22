/* ext2fs.h - what the kernel can ask of the ext2 library.
   Plain C types only: no lwext4 header is included here, on purpose.
   Paths are relative to the root of the ext2 disk ("" is the root itself, "/a/b" a file).
   Functions return 0 or a negative error number (-ENOENT, -EIO, ...) unless said otherwise. */
#ifndef EXT2FS_H
#define EXT2FS_H

#define EXT2_T_FILE 1
#define EXT2_T_DIR  2

int  ext2_available(void);                 /* 1 if a second disk is attached */
int  ext2_mount_rw(void);                  /* mounts it read-write */
void ext2_unmount(void);
int  ext2_is_mounted(void);

int  ext2_stat(const char *path, int *type, unsigned int *size, unsigned int *mode,
               unsigned int *uid, unsigned int *gid, unsigned int *ino);
int  ext2_create_file(const char *path);
int  ext2_mkdir(const char *path);
int  ext2_remove(const char *path, int is_dir);       /* a directory must be empty */
int  ext2_read(const char *path, unsigned int off, void *buf, unsigned int n);          /* bytes read, or -errno */
int  ext2_write(const char *path, unsigned int off, const void *buf, unsigned int n);   /* bytes written, or -errno */
int  ext2_truncate(const char *path, unsigned int size);
int  ext2_readdir(const char *path, unsigned int index, char *name, int *type, unsigned int *ino);   /* 0 = entry, 1 = end */
int  ext2_set_attr(const char *path, unsigned int mode, unsigned int uid, unsigned int gid);
void ext2_flush(void);

#endif
