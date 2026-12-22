#ifndef FS_H
#define FS_H

#define MAX_FILES 12
#define MAX_FILENAME 32
#define MAX_FILE_SECTORS 16
#define FS_START_LBA 2000

#define FS_TYPE_FILE 0
#define FS_TYPE_DIR  1

#define FS_OK 0
#define FS_ERR_EXISTS -1
#define FS_ERR_NOFILE -2
#define FS_ERR_FULL -3
#define FS_ERR_TOOLARGE -4
#define FS_ERR_BADNAME -5
#define FS_ERR_TOOBIG_BUFFER -6
#define FS_ERR_DISK -7
#define FS_ERR_NOTDIR -8
#define FS_ERR_ISDIR -9
#define FS_ERR_NOTEMPTY -10
#define FS_ERR_CYCLE -11
#define FS_ERR_CORRUPT -12
#define FS_ERR_PERM -13          /* permission denied */

#define FS_STATE_OK    0
#define FS_STATE_IOERR 1
#define FS_STATE_BAD   2

void fs_init(void);
int fs_create(const char *name);
int fs_write(const char *name, const unsigned char *data, unsigned int size);
int fs_read(const char *name, unsigned char *buffer, unsigned int buffer_capacity, unsigned int *size);
int fs_delete(const char *name);
void fs_list(void);
void fs_list_long(void);                       /* like ls -l: mode, owner, size, name */
int fs_chmod(const char *name, unsigned int mode);   /* owner or root */
int fs_chown(const char *name, unsigned int uid);    /* root only */
void fs_selftest(void);
int fs_status(void);
int fs_format(void);

int fs_mkdir(const char *name);
int fs_chdir(const char *name);
void fs_pwd(char *buffer, unsigned int capacity);

int fs_move(const char *name, const char *dest);
int fs_copy(const char *name, const char *dest);
int fs_complete(const char *prefix, char *out, unsigned int out_cap);
void fs_list_prefix(const char *prefix);

#endif
