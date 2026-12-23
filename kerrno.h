#ifndef KERRNO_H
#define KERRNO_H

/* Error numbers (same values as Linux, so system calls can return them later).
   Kernel functions return -E... on failure. */

#define EPERM         1
#define ESRCH         3
#define EINTR         4
#define ENOEXEC       8
#define ECHILD       10
#define EAGAIN       11
#define E2BIG         7
#define ENFILE       23
#define ENOTTY       25
#define ESPIPE       29
#define EPIPE        32
#define ERANGE       34
#define ENOENT        2
#define EIO           5
#define EBADF         9
#define ENOMEM       12
#define EACCES       13
#define EFAULT       14
#define EBUSY        16
#define EEXIST       17
#define EXDEV        18
#define ENODEV       19
#define ENOTDIR      20
#define EISDIR       21
#define EINVAL       22
#define EMFILE       24
#define EFBIG        27
#define ENOSPC       28
#define ENAMETOOLONG 36
#define ENOSYS       38
#define ENOTEMPTY    39

#endif
