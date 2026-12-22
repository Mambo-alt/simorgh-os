#ifndef INITRD_H
#define INITRD_H

/* Creates the first directories and files in the VFS: /bin with the test
   programs, /etc, /tmp, /dev (device files) and /home. */

void initrd_init(void);
void initrd_write_passwd(void);        /* regenerates /etc/passwd and /etc/group from the user table */
int  initrd_make_home(const char *user);   /* creates /home/<user> (mode 0700, owned by the user) if missing */

#endif
