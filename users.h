#ifndef USERS_H
#define USERS_H

/*
 * User accounts. The table lives in memory and is saved to two reserved
 * disk areas (A/B copies with a generation number and a CRC, so a power
 * cut during a save never destroys the last good copy). Passwords are never
 * stored: only a random salt and a slow salted SHA-256 hash.
 * Later this moves to /etc/passwd and /etc/shadow on a real file system.
 */

#define USER_NAME_MAX 16
#define USER_MAX      12                 /* includes the admin account */
#define PW_MIN        4
#define PW_MAX        64

#define USERS_OK           0
#define USERS_E_NAME      -1
#define USERS_E_EXISTS    -2
#define USERS_E_FULL      -3
#define USERS_E_RESERVED  -4
#define USERS_E_NOUSER    -5
#define USERS_E_PWLEN     -6
#define USERS_E_IO        -7
#define USERS_E_ADMIN     -8                 /* cannot be done to the admin account */

int         users_init(void);                  /* load from disk, returns user count */
int         users_count(void);                 /* normal users only: the admin account is not counted */
const char *users_name(int index);             /* index 0..users_count()-1, normal users only */
const char *users_name_of_uid(unsigned int uid);   /* 0 if nobody has this uid ("admin" for uid 0) */
int         users_uid(const char *name);       /* -1 if there is no such user */
int         users_exists(const char *name);
int         users_has_password(const char *name);

int         users_add(const char *name);       /* USERS_OK or USERS_E_* */
int         users_delete(const char *name);
int         users_can_sudo(const char *name);  /* 1 if the user may run sudo (admin always may) */
int         users_set_sudo(const char *name, int allowed);
int         users_set_password(const char *name, const char *password);
int         users_check_password(const char *name, const char *password);  /* 1 = correct */
int         users_save(void);                  /* USERS_OK or USERS_E_IO */

void        users_selftest(void);              /* 'accounttest' command */

#endif
