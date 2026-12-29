#include "shell.h"
#include "screen.h"
#include "fs.h"
#include "disk.h"
#include "pci.h"
#include "rtl8139.h"
#include "net.h"
#include "heap.h"
#include "vmm.h"
#include "vfs.h"
#include "kerrno.h"
#include "proc.h"
#include "initrd.h"
#include "users.h"
#include "fmt.h"
#include "timer.h"

static inline void outb(unsigned short port, unsigned char val) {
    asm volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline unsigned char inb(unsigned short port) {
    unsigned char ret;
    asm volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}
static inline void outw(unsigned short port, unsigned short val) {
    asm volatile ("outw %0, %1" : : "a"(val), "Nd"(port));
}


static int str_eq(const char *a, const char *b) {
    int i = 0;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) return 0;
        i++;
    }
    return a[i] == b[i];
}

static int str_len(const char *s) {
    int i = 0;
    while (s[i] != '\0') i++;
    return i;
}

static int starts_with(const char *s, const char *prefix) {
    int i = 0;
    while (prefix[i] != '\0') {
        if (s[i] != prefix[i]) return 0;
        i++;
    }
    return 1;
}

#define LINE_MAX     127
#define HISTORY_MAX  16

static char line_buf[LINE_MAX + 1];
static int  line_len         = 0;
static int  line_cursor      = 0;
static int  input_start_row  = 0;
static int  input_start_col  = 0;
static int  input_max_used   = 0;

static char history[HISTORY_MAX][LINE_MAX + 1];
static int  history_count = 0;
static int  history_view  = -1;
static char history_saved[LINE_MAX + 1];

static void mem_zero(char *p, int n) {
    for (int i = 0; i < n; i++) p[i] = 0;
}

static void redraw_line(void) {
    screen_set_cursor(input_start_row, input_start_col);

    for (int i = 0; i < line_len; i++) putchar(line_buf[i]);

    for (int i = line_len; i < input_max_used; i++) putchar(' ');

    int abs = input_start_col + line_cursor;
    screen_set_cursor(input_start_row + abs / 80, abs % 80);
}

static void input_insert(char c) {
    if (line_len >= LINE_MAX) return;

    for (int i = line_len; i > line_cursor; i--) {
        line_buf[i] = line_buf[i - 1];
    }
    line_buf[line_cursor] = c;
    line_len++;
    line_cursor++;

    if (line_cursor == line_len) {
        putchar(c);
        if (line_len > input_max_used) input_max_used = line_len;
    } else {
        if (line_len > input_max_used) input_max_used = line_len;
        redraw_line();
    }
}

static void input_backspace(void) {
    if (line_cursor == 0) return;

    for (int i = line_cursor - 1; i < line_len - 1; i++) {
        line_buf[i] = line_buf[i + 1];
    }
    line_len--;
    line_cursor--;

    if (line_cursor == line_len) {
        putchar('\b');
        if (input_max_used > line_len) {
            putchar(' ');
            putchar('\b');
            input_max_used = line_len;
        }
    } else {
        redraw_line();
    }
}

static void input_delete(void) {
    if (line_cursor >= line_len) return;
    for (int i = line_cursor; i < line_len - 1; i++) {
        line_buf[i] = line_buf[i + 1];
    }
    line_len--;
    redraw_line();
}

static void history_apply_view(void) {
    const char *src;
    if (history_view == -1) src = history_saved;
    else                    src = history[history_count - 1 - history_view];

    int i = 0;
    while (src[i] && i < LINE_MAX) { line_buf[i] = src[i]; i++; }
    line_buf[i] = '\0';
    line_len    = i;
    line_cursor = i;

    if (line_len > input_max_used) input_max_used = line_len;
    redraw_line();
}

static void history_up(void) {
if (history_count == 0) return;
    if (history_view == -1) {
        int i = 0;
	while (i < line_len && i < LINE_MAX) { history_saved[i] = line_buf[i]; i++; }
        history_saved[i] = '\0';
    }
    int max_view = history_count - 1;
    if (history_view < max_view) {
        history_view++;
        history_apply_view();
    }
}

static void history_down(void) {
    if (history_view > -1) {
        history_view--;
        history_apply_view();
    }
}

static void history_add(const char *line) {
    if (line[0] == '\0') return;

    if (history_count > 0) {
        int last = history_count - 1;
        if (str_eq(history[last], line)) return;
    }

    if (history_count < HISTORY_MAX) {
        int i = 0;
        while (line[i] && i < LINE_MAX) { history[history_count][i] = line[i]; i++; }
        history[history_count][i] = '\0';
        history_count++;
    } else {
        for (int i = 0; i < HISTORY_MAX - 1; i++) {
            int j = 0;
            while (history[i + 1][j] && j < LINE_MAX) {
                history[i][j] = history[i + 1][j]; j++;
            }
            history[i][j] = '\0';
        }
        int i = 0;
        while (line[i] && i < LINE_MAX) { history[HISTORY_MAX - 1][i] = line[i]; i++; }
        history[HISTORY_MAX - 1][i] = '\0';
    }
}

static void tab_complete(void) {
    if (line_cursor != line_len) return;

    int start = line_cursor;
    while (start > 0 && line_buf[start - 1] != ' ') start--;
    int prefix_len = line_cursor - start;
    if (prefix_len == 0) return;

    char prefix[MAX_FILENAME];
    int n = prefix_len < MAX_FILENAME - 1 ? prefix_len : MAX_FILENAME - 1;
    for (int i = 0; i < n; i++) prefix[i] = line_buf[start + i];
    prefix[n] = '\0';

    char match[MAX_FILENAME + 2];
    int r = fs_complete(prefix, match, sizeof(match));

    if (r < 0) return;
    if (r == 0) {
        int mlen = str_len(match);

        line_len -= prefix_len;
        for (int i = 0; i < mlen && line_len < LINE_MAX; i++) {
            line_buf[line_len++] = match[i];
        }
        if (mlen > 0 && match[mlen - 1] != '/' && line_len < LINE_MAX) {
            line_buf[line_len++] = ' ';
        }
        line_buf[line_len] = '\0';
        line_cursor = line_len;
        if (line_len > input_max_used) input_max_used = line_len;
        redraw_line();
    } else {
        print("\n");
        fs_list_prefix(prefix);
        shell_prompt();
        for (int i = 0; i < line_len; i++) putchar(line_buf[i]);
        input_max_used = line_len;
        int abs = input_start_col + line_cursor;
        screen_set_cursor(input_start_row + abs / 80, abs % 80);
    }
}

/* ---- who is using the shell ---- */

static char session_user[USER_NAME_MAX + 1] = "admin";    /* the live session account */
static int  session_uid = 0;
static int  locked = 0;              /* 1 = the console waits at "simorgh login:" */
static int  quiet = 0;               /* 1 = shell_prompt() prints nothing (inside sudo) */

#define SU_DEPTH 4
static char su_stack[SU_DEPTH][USER_NAME_MAX + 1];   /* sessions we can return to with logout */
static int  su_depth = 0;

static int is_admin(void) {
    return session_uid == 0;
}

static void copy_name(char *dst, const char *src) {
    int i = 0;
    while (src[i] && i < USER_NAME_MAX) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

/* Make `name` the active session. The shell is the kernel process, so it takes this
   user's rights: every file command typed at the prompt is checked as this user. */
static void set_session(const char *name) {
    copy_name(session_user, name);
    int uid = str_eq(name, "admin") ? 0 : users_uid(name);
    session_uid = uid < 0 ? 65534 : uid;                     /* unknown = nobody */
    current->uid = session_uid;
    current->gid = session_uid;
}

static void delay_1s(void) {
    unsigned int t0 = timer_ms();
    while (timer_ms() - t0 < 1000) { }                       /* wrong password: wait a second */
}

/* sudo runs one command as admin and then goes back to who you were */
static int  sudo_active = 0;
static char sudo_saved[USER_NAME_MAX + 1];

static void sudo_end(void) {
    if (!sudo_active) return;
    sudo_active = 0;
    set_session(sudo_saved);
}

/* ---- hidden password entry (used by passadd and login) ---- */

static int  pw_mode = 0;      /* 0 = off, 1 = new password, 2 = retype, 3 = login, 4 = current password (before a change), 5 = sudo, 6 = su */
static char pw_cmd[LINE_MAX + 1];        /* the command waiting for the sudo password */
static char pw_user[USER_NAME_MAX + 1];
static char pw_first[PW_MAX + 1];
static char pw_buf[PW_MAX + 1];
static int  pw_len = 0;

static void pw_wipe(void) {
    for (int i = 0; i < PW_MAX + 1; i++) { pw_first[i] = 0; pw_buf[i] = 0; }
    pw_len = 0;
    pw_mode = 0;
    sudo_end();                         /* a sudo command that was still asking is finished now */
}

static void pw_ask(int mode, const char *user, const char *label) {
    copy_name(pw_user, user);
    pw_len = 0;
    pw_mode = mode;
    print(label);
    print(": ");
    set_input_boundary();
}

static void run_sudo(char *cmd) {
    copy_name(sudo_saved, session_user);
    sudo_active = 1;
    set_session("admin");
    quiet = 1;
    shell_execute(cmd);
    quiet = 0;
    if (pw_mode == 0) {                 /* done; if the command is asking for a password, pw_wipe() ends sudo later */
        sudo_end();
        shell_prompt();
    }
}

static void pw_start(const char *user) {
    int i = 0;
    while (user[i] && i < USER_NAME_MAX) { pw_user[i] = user[i]; i++; }
    pw_user[i] = '\0';
    pw_len = 0;
    pw_mode = 1;
    print("New password for ");
    print(pw_user);
    print(": ");
    set_input_boundary();
}

static void pw_start_login(const char *user) {
    int i = 0;
    while (user[i] && i < USER_NAME_MAX) { pw_user[i] = user[i]; i++; }
    pw_user[i] = '\0';
    pw_len = 0;
    pw_mode = 3;
    print("Password for ");
    print(pw_user);
    print(": ");
    set_input_boundary();
}

static void pw_event(key_event_t *ev) {
    switch (ev->type) {
        case KEY_CHAR:
            if (pw_len < PW_MAX) pw_buf[pw_len++] = ev->ch;      /* nothing is echoed */
            break;

        case KEY_BACKSPACE:
            if (pw_len > 0) pw_buf[--pw_len] = '\0';
            break;

        case KEY_CTRL_C:
            print("^C\n");
            pw_wipe();
            shell_prompt();
            break;

        case KEY_ENTER:
            putchar('\n');
            pw_buf[pw_len] = '\0';
            if (pw_mode == 3 || pw_mode == 6) {
                int su = (pw_mode == 6);
                if (users_check_password(pw_user, pw_buf)) {
                    if (su) copy_name(su_stack[su_depth++], session_user);
                    else    su_depth = 0;
                    set_session(pw_user);
                    locked = 0;
                    print(su ? "Switched to " : "Logged in as "); print(session_user); print(".\n");
                } else {
                    delay_1s();
                    print(su ? "su: Authentication failure.\n" : "Login incorrect.\n");
                }
                pw_wipe();
                shell_prompt();
            } else if (pw_mode == 4) {
                if (users_check_password(pw_user, pw_buf)) {
                    for (int i = 0; i < PW_MAX + 1; i++) pw_buf[i] = 0;
                    pw_len = 0;
                    pw_mode = 1;
                    print("New password for "); print(pw_user); print(": ");
                    set_input_boundary();
                } else {
                    delay_1s();
                    print("passwd: Authentication failure. Nothing changed.\n");
                    pw_wipe();
                    shell_prompt();
                }
            } else if (pw_mode == 5) {
                if (users_check_password(pw_user, pw_buf)) {
                    char cmd[LINE_MAX + 1];
                    int k = 0;
                    while (pw_cmd[k] && k < LINE_MAX) { cmd[k] = pw_cmd[k]; k++; }
                    cmd[k] = '\0';
                    pw_wipe();
                    run_sudo(cmd);
                } else {
                    delay_1s();
                    print("sudo: incorrect password.\n");
                    pw_wipe();
                    shell_prompt();
                }
            } else if (pw_mode == 1) {
                if (pw_len < PW_MIN) {
                    print("Password must be at least 4 characters. Nothing changed.\n");
                    pw_wipe();
                    shell_prompt();
                    return;
                }
                for (int i = 0; i <= pw_len; i++) pw_first[i] = pw_buf[i];
                for (int i = 0; i < PW_MAX + 1; i++) pw_buf[i] = 0;
                pw_len = 0;
                pw_mode = 2;
                print("Retype password: ");
                set_input_boundary();
            } else {
                int same = 1;
                for (int i = 0; i <= PW_MAX; i++) {
                    if (pw_first[i] != pw_buf[i]) same = 0;
                    if (pw_first[i] == '\0' && pw_buf[i] == '\0') break;
                }
                if (!same) {
                    print("Passwords do not match. Nothing changed.\n");
                } else if (users_set_password(pw_user, pw_buf) != USERS_OK) {
                    print("Error: could not set the password.\n");
                } else if (users_save() != USERS_OK) {
                    print("Password set, but it could not be saved to disk (it will be lost at reboot).\n");
                } else {
                    print("Password updated.\n");
                }
                pw_wipe();
                shell_prompt();
            }
            break;

        default:
            break;
    }
}

void shell_handle_event(key_event_t *ev) {

    if (screen_is_scrolled()) {
        switch (ev->type) {
            case KEY_UP:
            case KEY_PAGE_UP:
                screen_scroll(+5);
                return;

            case KEY_DOWN:
            case KEY_PAGE_DOWN:
                screen_scroll(-5);
                return;

            case KEY_HOME:
                screen_scroll_top();
                return;

            case KEY_END:
                screen_scroll_bottom();
                return;

            default:
                screen_scroll_bottom();
                break;
        }
    }

    if (ev->type == KEY_PAGE_UP) {
        screen_scroll(+5);
        return;
    }

    if (ev->type == KEY_UP && (ev->mods & 1)) {
        screen_scroll(+5);
        return;
    }
    if (ev->type == KEY_DOWN && (ev->mods & 1)) {
        screen_scroll(-5);
        return;
    }

    if (pw_mode) {
        pw_event(ev);
        return;
    }

    switch (ev->type) {
        case KEY_CHAR:
            input_insert(ev->ch);
            break;

        case KEY_ENTER:
            line_buf[line_len] = '\0';
            putchar('\n');
            history_add(line_buf);
            history_view = -1;
            input_max_used = 0;
            {
                char cmd[LINE_MAX + 1];
                int i = 0;
                while (line_buf[i] && i < LINE_MAX) { cmd[i] = line_buf[i]; i++; }
                cmd[i] = '\0';

                line_len = 0;
                line_cursor = 0;
                mem_zero(line_buf, LINE_MAX + 1);

                shell_execute(cmd);
            }
            break;

        case KEY_BACKSPACE: input_backspace(); break;
        case KEY_DELETE:    input_delete();    break;

        case KEY_LEFT:
            if (line_cursor > 0) {
                line_cursor--;
                int abs = input_start_col + line_cursor;
                screen_set_cursor(input_start_row + abs / 80, abs % 80);
            }
            break;

        case KEY_RIGHT:
            if (line_cursor < line_len) {
                line_cursor++;
                int abs = input_start_col + line_cursor;
                screen_set_cursor(input_start_row + abs / 80, abs % 80);
            }
            break;

        case KEY_HOME:
            line_cursor = 0;
            screen_set_cursor(input_start_row, input_start_col);
            break;

        case KEY_END:
            line_cursor = line_len;
            {
                int abs = input_start_col + line_cursor;
                screen_set_cursor(input_start_row + abs / 80, abs % 80);
            }
            break;

        case KEY_UP:   history_up();   break;
        case KEY_DOWN: history_down(); break;
        case KEY_TAB:  tab_complete(); break;

        case KEY_CTRL_L:
            clear_screen();
            shell_prompt();
            for (int i = 0; i < line_len; i++) putchar(line_buf[i]);
            input_max_used = line_len;
            {
                int abs = input_start_col + line_cursor;
                screen_set_cursor(input_start_row + abs / 80, abs % 80);
            }
            break;

        case KEY_CTRL_C:
            print("^C\n");
            line_len = 0;
            line_cursor = 0;
            history_view = -1;
            input_max_used = 0;
            mem_zero(line_buf, LINE_MAX + 1);
            shell_prompt();
            break;

        case KEY_CTRL_U:
            line_len = 0;
            line_cursor = 0;
            redraw_line();
            break;

        case KEY_CTRL_W: {
            int end = line_cursor;
            while (line_cursor > 0 && line_buf[line_cursor - 1] == ' ') line_cursor--;
            while (line_cursor > 0 && line_buf[line_cursor - 1] != ' ') line_cursor--;
            int removed = end - line_cursor;
            for (int i = line_cursor; i < line_len - removed; i++) {
                line_buf[i] = line_buf[i + removed];
            }
            line_len -= removed;
            redraw_line();
            break;
        }

        default: break;
    }
}
static void do_reboot(void) {
    unsigned char temp;
    do {
        temp = inb(0x64);
        if (temp & 1) inb(0x60);
    } while (temp & 2);
    outb(0x64, 0xFE);
    while (1) {
        asm volatile ("hlt");
    }
}

static void do_poweroff(void) {
    asm volatile ("cli");
    outw(0x604, 0x2000);      /* QEMU (new) / q35 */
    outw(0xB004, 0x2000);     /* QEMU (old) / Bochs */
    outw(0x4004, 0x3400);     /* VirtualBox */
    print("It is now safe to turn off the computer.\n");
    while (1) {
        asm volatile ("hlt");
    }
}

static void print_fs_error(int code) {
    if (code == FS_ERR_EXISTS) { print("Error: file already exists.\n"); return; }
    if (code == FS_ERR_NOFILE) { print("Error: file not found.\n"); return; }
    if (code == FS_ERR_FULL) { print("Error: filesystem is full.\n"); return; }
    if (code == FS_ERR_TOOLARGE) { print("Error: file too large.\n"); return; }
    if (code == FS_ERR_BADNAME) { print("Error: invalid filename.\n"); return; }
    if (code == FS_ERR_TOOBIG_BUFFER) { print("Error: file too large for buffer.\n"); return; }
    if (code == FS_ERR_DISK) { print("Error: disk error.\n"); return; }
    if (code == FS_ERR_NOTDIR) { print("Error: not a directory.\n"); return; }
    if (code == FS_ERR_ISDIR) { print("Error: is a directory.\n"); return; }
    if (code == FS_ERR_NOTEMPTY) { print("Error: directory not empty.\n"); return; }
    if (code == FS_ERR_CORRUPT) { print("Error: filesystem is damaged, writes are disabled. Use 'format yes' to reset.\n"); return; }
    if (code == FS_ERR_PERM) { print("Error: permission denied.\n"); return; }
    if (code == FS_ERR_CYCLE) { print("Error: cannot move a directory into itself or its child.\n"); return; }
    print("Error: filesystem error.\n");
}

/* current directory of the shell; every path goes through shell_abspath() before it reaches the VFS */
static char shell_cwd[VFS_PATH_MAX] = "/";

static int shell_abspath(const char *in, char *out) {
    char tmp[VFS_PATH_MAX * 2];
    unsigned int n = 0;
    if (in[0] != '/') {
        for (const char *q = shell_cwd; *q && n < VFS_PATH_MAX - 1; q++) tmp[n++] = *q;
        tmp[n++] = '/';
    }
    for (const char *q = in; *q && n < sizeof(tmp) - 1; q++) tmp[n++] = *q;
    tmp[n] = '\0';

    unsigned int o = 1, i = 0;
    out[0] = '/';
    while (tmp[i]) {
        while (tmp[i] == '/') i++;
        if (!tmp[i]) break;
        unsigned int st = i;
        while (tmp[i] && tmp[i] != '/') i++;
        unsigned int len = i - st;
        if (len == 1 && tmp[st] == '.') continue;
        if (len == 2 && tmp[st] == '.' && tmp[st + 1] == '.') {
            while (o > 1 && out[o - 1] != '/') o--;
            if (o > 1) o--;
            continue;
        }
        if (o + 1 + len >= VFS_PATH_MAX) return -ENAMETOOLONG;
        if (o > 1) out[o++] = '/';
        for (unsigned int k = 0; k < len; k++) out[o++] = tmp[st + k];
    }
    out[o] = '\0';
    return 0;
}

void shell_prompt(void) {
    if (quiet) return;
    if (locked) {
        print("simorgh login: ");
    } else {
        print(session_user);
        print("@simorgh:");
        print(shell_cwd);
        print("> ");
    }
    set_input_boundary();
    screen_get_cursor(&input_start_row, &input_start_col);
    input_max_used = 0;
}

void shell_init(void) {
    fs_init();
    { extern int sfsvfs_init(void); sfsvfs_init(); }
    line_len       = 0;
    line_cursor    = 0;
    history_count  = 0;
    history_view   = -1;
    input_max_used = 0;
    mem_zero(line_buf, LINE_MAX + 1);
set_session("admin");
    if (users_has_password("admin")) {
        locked = 1;                                       /* admin has a password: nobody gets in without it */
        copy_name(session_user, "");
        session_uid = 65534; current->uid = current->gid = 65534;
        print("\nSimorgh. Log in as 'admin' or as one of the users.\n");
    } else {
        print("\nLive session: you are 'admin'. Type 'help' for commands.\n");
        print("Note: admin has no password. Set one: passadd admin\n");
    }
    if (locked) {
    } else if (users_count() == 0) {
        print("Setup: no users yet. Create one with 'useradd <name>', then 'passadd <name>'.\n");
    } else {
        print("Users:");
        for (int i = 0; i < users_count(); i++) { print(" "); print(users_name(i)); }
        print("  (log in with 'login <name>')\n");
    }
    if (fs_status() == FS_STATE_BAD) {
        print("Warning: filesystem is damaged or unrecognized. Writes are disabled.\n");
        print("Use 'format yes' to reset it (all data will be lost).\n");
    } else if (fs_status() == FS_STATE_IOERR) {
        print("Warning: could not read the disk. Writes are disabled.\n");
    }
    shell_prompt();
}

/* Runs "/bin/<word>" (or an absolute path) with the rest of the line as arguments.
   Returns 0 when there is no such program. */
static int run_program(char *line) {
    char *argv[16];
    char path[64];
    int argc = 0;
    char *p = line;

    while (*p && argc < 15) {
        while (*p == ' ') p++;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = '\0';
    }
    if (argc == 0) return 0;
    argv[argc] = 0;

    if (argv[0][0] == '/') {
        int n = 0;
        while (argv[0][n] && n < 63) { path[n] = argv[0][n]; n++; }
        path[n] = '\0';
    } else {
        int n = 0;
        const char *pre = "/bin/";
        while (pre[n]) { path[n] = pre[n]; n++; }
        for (int i = 0; argv[0][i] && n < 63; i++) path[n++] = argv[0][i];
        path[n] = '\0';
    }

    vfs_stat_t st;
    if (vfs_stat(path, &st) != 0 || st.type != VFS_FILE) return 0;

    int uid = session_uid;
    int status = 0;
    int r = proc_run_foreground(path, argv, uid, &status);
    if (r < 0) {
        print(argv[0]); print(": cannot run (error "); print_dec((unsigned int)-r); print(")\n");
    } else if (status & 0x7F) {
        print("[process ended by signal "); print_dec((unsigned int)(status & 0x7F)); print("]\n");
    } else if (status != 0) {
        print("[exit status "); print_dec((unsigned int)((status >> 8) & 0xFF)); print("]\n");
    }
    return 1;
}

/* ---- small helpers for the account and permission commands ---- */

static char *tok(char **p) {                      /* next space-separated word, or 0 */
    char *q = *p;
    while (*q == ' ') q++;
    if (!*q) { *p = q; return 0; }
    char *t = q;
    while (*q && *q != ' ') q++;
    if (*q) *q++ = '\0';
    *p = q;
    return t;
}

static int parse_octal(const char *q, unsigned int *out) {
    unsigned int v = 0;
    int n = 0;
    if (!*q) return 0;
    for (; *q; q++, n++) {
        if (*q < '0' || *q > '7' || n >= 4) return 0;
        v = v * 8 + (unsigned int)(*q - '0');
    }
    *out = v;
    return 1;
}

static int has_slash(const char *q) {
    for (; *q; q++) if (*q == '/') return 1;
    return 0;
}

static void print_octal4(unsigned int v) {
    for (int sh = 9; sh >= 0; sh -= 3) putchar((char)('0' + ((v >> sh) & 7)));
}

static void print_errno(int r) {
    switch (-r) {
        case 1:  print("Operation not permitted"); break;
        case 2:  print("No such file or directory"); break;
        case 13: print("Permission denied"); break;
        case 17: print("File exists"); break;
        case 16: print("Device or resource busy"); break;
        case 18: print("Cross-device move not supported"); break;
        case 22: print("Invalid argument"); break;
        case 38: print("Not supported by this file system"); break;
        case 20: print("Not a directory"); break;
        case 21: print("Is a directory"); break;
        case 39: print("Directory not empty"); break;
        default: print("error "); print_dec((unsigned int)-r); break;
    }
    print("\n");
}

static int resolve_uid(const char *who) {         /* user name or number -> uid, -1 if unknown */
    if (str_eq(who, "admin")) return 0;
    if (users_exists(who)) return users_uid(who);
    int v = 0;
    if (!*who) return -1;
    for (const char *q = who; *q; q++) {
        if (*q < '0' || *q > '9') return -1;
        v = v * 10 + (*q - '0');
    }
    return v;
}

static void print_id(const char *name) {
    int uid = str_eq(name, "admin") ? 0 : users_uid(name);
    print("uid="); print_dec((unsigned int)uid); print("("); print(name); print(") ");
    print("gid="); print_dec((unsigned int)uid); print("("); print(name); print(") ");
    print("groups="); print_dec((unsigned int)uid); print("("); print(name); print(")");
    if (users_can_sudo(name)) print(",27(sudo)");
    print("\n");
}

/* ls -l for a directory of the VFS (tmpfs, /dev, later ext2) */
static void vfs_long_list(const char *dir) {
    int fd = vfs_open(dir, O_RDONLY);
    if (fd < 0) { print("vls: "); print_errno(fd); return; }
    vfs_dirent_t de;
    int shown = 0;
    for (unsigned int i = 0; vfs_readdir(fd, i, &de) == 0; i++) {
        char full[VFS_PATH_MAX];
        unsigned int n = 0;
        for (const char *q = dir; *q && n < sizeof(full) - 2; q++) full[n++] = *q;
        if (n == 0 || full[n - 1] != '/') full[n++] = '/';
        for (const char *q = de.name; *q && n < sizeof(full) - 1; q++) full[n++] = *q;
        full[n] = '\0';
        vfs_stat_t st;
        if (vfs_stat(full, &st) != 0) continue;
        char ms[11];
        ms[0] = st.type == VFS_DIR ? 'd' : st.type == VFS_CHR ? 'c' : '-';
        for (int k = 0; k < 9; k++) ms[1 + k] = (st.mode & (0400u >> k)) ? "rwxrwxrwx"[k] : '-';
        if (st.mode & VFS_ISVTX) ms[9] = (ms[9] == 'x') ? 't' : 'T';
        ms[10] = '\0';
        const char *owner = users_name_of_uid(st.uid);
        print(ms); print("  ");
        print(owner ? owner : "?");
        for (int k = str_len(owner ? owner : "?"); k < 8; k++) print(" ");
        print("  "); print_dec(st.size); print("  ");
        print(de.name);
        if (st.type == VFS_DIR) print("/");
        print("\n");
        shown++;
    }
    if (!shown) print("(empty)\n");
    vfs_close(fd);
}

/* plain ls: names only, directories end with / ; "." and ".." are hidden */
static void vfs_short_list(const char *dir) {
    int fd = vfs_open(dir, O_RDONLY);
    if (fd < 0) { print("ls: "); print_errno(fd); return; }
    vfs_dirent_t de;
    int shown = 0;
    for (unsigned int i = 0; vfs_readdir(fd, i, &de) == 0; i++) {
        if (str_eq(de.name, ".") || str_eq(de.name, "..")) continue;
        print(de.name);
        if (de.type == VFS_DIR) print("/");
        print("  ");
        shown++;
    }
    if (shown) print("\n"); else print("(empty)\n");
    vfs_close(fd);
}

static int is_session_command(const char *c) {    /* things that change who you are: not allowed inside sudo */
    return str_eq(c, "su") || starts_with(c, "su ") || starts_with(c, "login") ||
           str_eq(c, "logout") || starts_with(c, "sudo");
}

void perm_selftest(void);
void ext2_test(void);
void ext2_fstest(void);

void shell_execute(char *line) {
    if (str_len(line) == 0) {
        shell_prompt();
        return;
    }

    if (locked) {                      /* the login prompt: what is typed is the user name */
        pw_ask(3, line, "Password");   /* also asked for names that do not exist, so it does not leak which do */
        return;
    }

    if (str_eq(line, "help")) {
        print("Commands:\n");
        print("  help            - show this list\n");
        print("  info            - show OS info\n");
        print("  clear           - clear the screen\n");
        print("  echo <text>     - print text\n");
        print("  ls              - list files/dirs\n");
        print("  cat <file>      - show file content\n");
        print("  write <file> <t>- create/overwrite file with text\n");
        print("  rm <name>       - delete a file or empty dir\n");
        print("  mkdir <name>    - create a directory\n");
        print("  cd <name>       - change directory (.. or / supported)\n");
        print("  pwd             - print current directory\n");
        print("  mv <src> <dst>  - rename, or move into a directory\n");
        print("  cp <src> <dst>  - copy a file\n");
        print("  fstest          - run filesystem self-test\n");
        print("  heap            - show kernel heap usage\n");
        print("  heaptest        - run heap self-test\n");
        print("  memtest         - run paging self-test\n");
        print("  vfstest         - run VFS self-test\n");
        print("  bdtest          - run second-disk (ext2) read self-test\n");
        print("  proctest        - run process self-test\n");
        print("  <program> [args] - run /bin/<program> (hello, ls, cat, catline, ...)\n");
        print("  accounttest     - run account self-test\n");
        print("  useradd <name>  - create a user (admin)\n");
        print("  userdel <name>  - delete a user (admin)\n");
        print("  passadd <name>  - set a user's password; 'passwd' changes your own\n");
        print("  sudoadd/sudodel <name> - give / take the right to use sudo (admin)\n");
        print("  login <name>    - log in as a user (asks the password)\n");
        print("  su [name]       - become another user (admin by default); logout returns\n");
        print("  sudo <command>  - run one command as admin (asks your own password)\n");
        print("  logout          - leave the session (back to the login prompt if admin has a password)\n");
        print("  whoami, id, users - who you are, your ids, all accounts\n");
        print("  ls -l           - list with owner and permissions; vls <dir> does it for /bin, /home, ...\n");
        print("  chmod <mode> <file>, chown <user> <file>, umask [mode] - permissions\n");
        print("  permtest        - run permission self-test (admin)\n");
        print("  ext2test        - show what is on the second disk (ext2)\n");
        print("  ext2fstest      - run the ext2 file system self-test (admin)\n");
        print("  vls, vcat, vwrite, vmkdir, vrm - files on the VFS: /home (ext2), /etc, /tmp ...\n");
        print("  pci             - list PCI devices\n");
        print("  net             - show network card info\n");
        print("  nettest         - ARP test to the QEMU gateway\n");
        print("  get ping <ip|site> - ping an IP or website (get ping google.com)\n");
        print("  get ip <site>   - find the IP address of a website\n");
        print("  get dhcp        - get an IP address from the network (DHCP)\n");
        print("  get config      - show IP, gateway, DNS and MAC\n");
        print("  format yes      - erase and reset the filesystem\n");
        print("  reboot          - restart the system\n");
        print("\nKey bindings:\n");
        print("  Up/Down         - command history\n");
        print(" Shift+Up/Down    - scroll through output\n");
        print("  Left/Right      - move cursor\n");
        print("  Home/End        - jump to start/end\n");
        print("  Tab             - autocomplete filename\n");
        print("  Ctrl+L          - clear screen\n");
        print("  Ctrl+C          - cancel current line\n");
        print("  Ctrl+U          - clear whole line\n");
        print("  Ctrl+W          - delete last word\n");
        shell_prompt();
        return;
    }

    if (str_eq(line, "info")) {
        print("Simorgh OS\n");
	print("Release: stability update\n");
        print("Version 0.6.1\n");
        print("Architecture: x86\n");
        print("Kernel: Simorgh Kernel\n");
        print("Filesystem: SimorghFS\n");
        print("Shell: Simorgh Shell\n");
        shell_prompt();
        return;
    }

    if (str_eq(line, "clear")) {
        clear_screen();
        shell_prompt();
        return;
    }

    if (starts_with(line, "echo ")) {
        print(line + 5);
        print("\n");
        shell_prompt();
        return;
    }

    if (str_eq(line, "ls") || starts_with(line, "ls ")) {
        const char *arg = shell_cwd;
        char full[VFS_PATH_MAX];
        int longfmt = 0;
        const char *a = line + 2;
        while (*a == ' ') a++;
        if (starts_with(a, "-l")) { longfmt = 1; a += 2; while (*a == ' ') a++; }
        if (*a && shell_abspath(a, full) == 0) arg = full;
        if (longfmt) vfs_long_list(arg); else vfs_short_list(arg);
        shell_prompt();
        return;
    }

    if (str_eq(line, "pwd")) {
        print(shell_cwd);
        print("\n");
        shell_prompt();
        return;
    }

if (str_eq(line, "cat") || str_eq(line, "write") || str_eq(line, "rm") ||
    str_eq(line, "mkdir") || str_eq(line, "cd") ||
    str_eq(line, "mv") || str_eq(line, "cp")) {
        print("Error: invalid argument.\n");
        shell_prompt();
        return;
    }

    if (starts_with(line, "cat ")) {
        char full[VFS_PATH_MAX];
        int r = shell_abspath(line + 4, full);
        int fd = (r == 0) ? vfs_open(full, O_RDONLY) : r;
        if (fd < 0) { print("cat: "); print_errno(fd); }
        else {
            char buf[129];
            int n;
            char last = '\n';
            while ((n = vfs_read(fd, buf, 128)) > 0) { buf[n] = '\0'; print(buf); last = buf[n - 1]; }
            if (n < 0) { print("cat: "); print_errno(n); }
            else if (last != '\n') print("\n");
            vfs_close(fd);
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "write ")) {
        char *rest = line + 6;
        int i = 0;
        while (rest[i] != '\0' && rest[i] != ' ') i++;
        if (rest[i] == '\0') {
            print("Error: invalid argument.\n");
        } else {
            rest[i] = '\0';
            char *content = rest + i + 1;
            char full[VFS_PATH_MAX];
            int r = shell_abspath(rest, full);
            int fd = (r == 0) ? vfs_open(full, O_WRONLY | O_CREAT | O_TRUNC) : r;
            if (fd < 0) { print("write: "); print_errno(fd); }
            else {
                int n = vfs_write(fd, content, (unsigned int)str_len(content));
                if (n < 0) { print("write: "); print_errno(n); }
                else print("File written.\n");
                vfs_close(fd);
            }
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "rm ")) {
        char full[VFS_PATH_MAX];
        vfs_stat_t st;
        int r = shell_abspath(line + 3, full);
        if (r == 0) r = vfs_stat(full, &st);
        if (r == 0) r = (st.type == VFS_DIR) ? vfs_rmdir(full) : vfs_unlink(full);
        if (r < 0) { print("rm: "); print_errno(r); }
        else print("Deleted.\n");
        shell_prompt();
        return;
    }

    if (starts_with(line, "mkdir ")) {
        char full[VFS_PATH_MAX];
        int r = shell_abspath(line + 6, full);
        if (r == 0) r = vfs_mkdir(full);
        if (r < 0) { print("mkdir: "); print_errno(r); }
        else print("Directory created.\n");
        shell_prompt();
        return;
    }

    if (starts_with(line, "cd ")) {
        char full[VFS_PATH_MAX];
        vfs_stat_t st;
        int r = shell_abspath(line + 3, full);
        if (r == 0) r = vfs_stat(full, &st);
        if (r == 0 && st.type != VFS_DIR) r = -ENOTDIR;
        if (r == 0) r = vfs_access(full, VFS_X);
        if (r < 0) {
            print("cd: "); print_errno(r);
        } else {
            unsigned int k = 0;
            while (full[k]) { shell_cwd[k] = full[k]; k++; }
            shell_cwd[k] = '\0';
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "mv ")) {
        char *rest = line + 3;
        int i = 0;
        while (rest[i] != '\0' && rest[i] != ' ') i++;
        if (rest[i] == '\0') {
            print("Error: invalid argument.\n");
        } else {
            rest[i] = '\0';
            char *src = rest;
            char *dst = rest + i + 1;
            char fsrc[VFS_PATH_MAX], fdst[VFS_PATH_MAX];
            int r = shell_abspath(src, fsrc);
            if (r == 0) r = shell_abspath(dst, fdst);
            if (r == 0) r = vfs_rename(fsrc, fdst);
            if (r < 0) { print("mv: "); print_errno(r); }
            else print("Moved.\n");
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "cp ")) {
        char *rest = line + 3;
        int i = 0;
        while (rest[i] != '\0' && rest[i] != ' ') i++;
        if (rest[i] == '\0') {
            print("Error: invalid argument.\n");
        } else {
            rest[i] = '\0';
            char *src = rest;
            char *dst = rest + i + 1;
            int r = fs_copy(src, dst);
            if (r == FS_OK) {
                print("Copied.\n");
            } else {
                print_fs_error(r);
            }
        }
        shell_prompt();
        return;
    }

    if (str_eq(line, "get") || starts_with(line, "get ")) {
        net_cmd_get(line + 3);
        shell_prompt();
        return;
    }

    if (str_eq(line, "pci")) {
        pci_list();
        shell_prompt();
        return;
    }

    if (str_eq(line, "net")) {
        rtl8139_print_info();
        shell_prompt();
        return;
    }

    if (str_eq(line, "nettest")) {
        rtl8139_arp_test();
        shell_prompt();
        return;
    }

    if ((str_eq(line, "fstest") || str_eq(line, "vfstest") || str_eq(line, "accounttest") ||
         str_eq(line, "permtest") || str_eq(line, "ext2fstest") || str_eq(line, "format yes")) && !is_admin()) {
        print("Permission denied: only admin can run this.\n");
        shell_prompt();
        return;
    }

    if (str_eq(line, "fstest")) {
        fs_selftest();
        shell_prompt();
        return;
    }

    if (str_eq(line, "heap")) {
        heap_print_info();
        shell_prompt();
        return;
    }

    if (str_eq(line, "heaptest")) {
        heap_selftest();
        shell_prompt();
        return;
    }

    if (str_eq(line, "memtest")) {
        vmm_selftest();
        shell_prompt();
        return;
    }

    if (str_eq(line, "bdtest")) {
        bd_selftest();
        shell_prompt();
        return;
    }

    if (str_eq(line, "vfstest")) {
        vfs_selftest();
        shell_prompt();
        return;
    }

    if (str_eq(line, "proctest")) {
        proc_selftest();
        shell_prompt();
        return;
    }

    /* ================= accounts, sessions and permissions ================= */

    {
        static const char *const usage[][2] = {
            { "useradd",  "Usage: useradd <name>\n" },
            { "passadd",  "Usage: passadd <name>\n" },
            { "userdel",  "Usage: userdel <name>\n" },
            { "sudoadd",  "Usage: sudoadd <name>   (lets the user run sudo)\n" },
            { "sudodel",  "Usage: sudodel <name>   (takes the sudo right away)\n" },
            { "login",    "Usage: login <name>\n" },
            { "sudo",     "Usage: sudo <command>   (runs one command as admin)\n" },
            { "chmod",    "Usage: chmod <octal mode> <file>      e.g. chmod 640 notes.txt\n" },
            { "chown",    "Usage: chown <user> <file>            (admin only)\n" },
        };
        for (unsigned int u = 0; u < sizeof(usage) / sizeof(usage[0]); u++) {
            if (str_eq(line, usage[u][0])) { print(usage[u][1]); shell_prompt(); return; }
        }
    }

    if (starts_with(line, "useradd ")) {
        char *name = line + 8;
        if (!is_admin()) {
            print("Permission denied: only admin can create users.\n");
            shell_prompt();
            return;
        }
        int r = users_add(name);
        if (r == USERS_OK) {
            print("User '"); print(name); print("' created (uid ");
            print_dec((unsigned int)users_uid(name));
            print(").\nSet its password with: passadd "); print(name); print("\n");
            if (users_save() != USERS_OK) {
                print("Warning: could not save to disk, the user will be lost at reboot.\n");
            }
            initrd_write_passwd();
            initrd_make_home(name);                 /* /home/<name>, private to the user */
        } else if (r == USERS_E_NAME) {
            print("Invalid name. Use 1-16 characters: lowercase letters, digits, '_' or '-', starting with a letter or '_'.\n");
        } else if (r == USERS_E_EXISTS) {
            print("That user already exists.\n");
        } else if (r == USERS_E_RESERVED) {
            print("That name is reserved.\n");
        } else if (r == USERS_E_FULL) {
            print("Too many accounts (maximum "); print_dec(USER_MAX - 1); print(" users).\n");
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "userdel ")) {
        char *name = line + 8;
        int busy = str_eq(name, session_user);
        for (int i = 0; i < su_depth; i++) if (str_eq(name, su_stack[i])) busy = 1;
        if (!is_admin()) {
            print("Permission denied: only admin can delete users.\n");
        } else if (str_eq(name, "admin")) {
            print("The admin account cannot be deleted.\n");
        } else if (!users_exists(name)) {
            print("No such user: "); print(name); print("\n");
        } else if (busy) {
            print("That user is logged in. Log out first.\n");
        } else {
            users_delete(name);
            if (users_save() != USERS_OK) print("Warning: could not save to disk, the user may come back at reboot.\n");
            initrd_write_passwd();
            char home[VFS_PATH_MAX] = "/home/";
            unsigned int n = 6;
            for (const char *q = name; *q && n < sizeof(home) - 1; q++) home[n++] = *q;
            home[n] = '\0';
            if (vfs_rmdir(home) == 0) {
                print("User deleted.\n");
            } else {
                print("User deleted. Their home "); print(home); print(" still has files: remove them yourself.\n");
            }
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "sudoadd ") || starts_with(line, "sudodel ")) {
        char *name = line + 8;
        int give = (line[4] == 'a');
        if (!is_admin()) {
            print("Permission denied: only admin can change who may use sudo.\n");
        } else {
            int r = users_set_sudo(name, give);
            if (r == USERS_E_NOUSER) {
                print("No such user: "); print(name); print("\n");
            } else if (r == USERS_E_ADMIN) {
                print("admin can always use sudo.\n");
            } else {
                if (users_save() != USERS_OK) print("Warning: could not save to disk.\n");
                initrd_write_passwd();
                print(give ? "User may now use sudo.\n" : "User may no longer use sudo.\n");
            }
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "passadd ") || str_eq(line, "passwd")) {
        char *name = str_eq(line, "passwd") ? session_user : line + 8;
        if (!is_admin() && !str_eq(name, session_user)) {
            print("Permission denied: you can only change your own password.\n");
            shell_prompt();
            return;
        }
        if (!users_exists(name)) {
            print("No such user: "); print(name);
            print(". Create it first with: useradd "); print(name); print("\n");
            shell_prompt();
            return;
        }
        if (!is_admin() && users_has_password(name)) {
            pw_ask(4, name, "Current password");        /* nobody changes a password without knowing the old one */
        } else {
            pw_start(name);           /* the prompt comes back when the password is done */
        }
        return;
    }

    if (starts_with(line, "login ")) {
        char *name = line + 6;
        if (sudo_active) {
            print("login cannot run under sudo.\n");
            shell_prompt();
            return;
        }
        if (!users_exists(name) || !users_has_password(name)) {
            /* same message for "no such user" and "no password", so it does not leak which */
            delay_1s();
            print("Login incorrect.\n");
            shell_prompt();
            return;
        }
        pw_start_login(name);     /* the prompt comes back when the password is done */
        return;
    }

    if (str_eq(line, "logout")) {
        if (sudo_active) {
            print("logout cannot run under sudo.\n");
        } else if (su_depth > 0) {
            set_session(su_stack[--su_depth]);          /* leave the su session, back to who you were */
            print("Back to "); print(session_user); print(".\n");
        } else if (!users_has_password("admin")) {
            if (is_admin()) {
                print("You are already the admin session.\n");
            } else {
                print("Logged out "); print(session_user); print(".\n");
                set_session("admin");                    /* live system without an admin password: nothing to protect */
            }
        } else {
            print("Logged out "); print(session_user); print(".\n");
            locked = 1;                                  /* the console goes back to the login prompt */
            copy_name(session_user, "");
            session_uid = 65534; current->uid = current->gid = 65534;
        }
        shell_prompt();
        return;
    }

    if (str_eq(line, "su") || starts_with(line, "su ")) {
        const char *target = line[2] ? line + 3 : "admin";
        if (sudo_active) {
            print("su cannot run under sudo.\n");
        } else if (!users_exists(target)) {
            print("su: user '"); print(target); print("' does not exist.\n");
        } else if (str_eq(target, session_user)) {
            print("You are already "); print(target); print(".\n");
        } else if (su_depth >= SU_DEPTH) {
            print("su: too many nested sessions. Use logout first.\n");
        } else if (is_admin() || (str_eq(target, "admin") && !users_has_password("admin"))) {
            copy_name(su_stack[su_depth++], session_user);    /* admin needs no password; neither does an admin with none set */
            set_session(target);
            print("Switched to "); print(session_user); print(". 'logout' takes you back.\n");
        } else if (!users_has_password(target)) {
            delay_1s();
            print("su: Authentication failure.\n");
        } else {
            pw_ask(6, target, "Password");
            return;
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "sudo ")) {
        char *cmd = line + 5;
        while (*cmd == ' ') cmd++;
        if (!*cmd) {
            print("Usage: sudo <command>   (runs one command as admin)\n");
        } else if (sudo_active || is_session_command(cmd)) {
            print("sudo: that command cannot run under sudo. Use 'su' to become admin.\n");
        } else if (is_admin()) {
            shell_execute(cmd);                          /* already admin: nothing to elevate */
            return;
        } else if (!users_can_sudo(session_user)) {
            print("sudo: "); print(session_user); print(" is not allowed to use sudo. Ask admin to run: sudoadd ");
            print(session_user); print("\n");
        } else if (!users_has_password(session_user)) {
            print("sudo: set your own password first with: passwd\n");
        } else {
            int k = 0;
            while (cmd[k] && k < LINE_MAX) { pw_cmd[k] = cmd[k]; k++; }
            pw_cmd[k] = '\0';
            char label[48] = "[sudo] password for ";
            int n = 20;
            for (const char *q = session_user; *q && n < 46; q++) label[n++] = *q;
            label[n] = '\0';
            pw_ask(5, session_user, label);
            return;
        }
        shell_prompt();
        return;
    }

    if (str_eq(line, "users")) {
        print("admin     uid 0     sudo (always)");
        if (is_admin()) print(users_has_password("admin") ? "   password set" : "   NO password (open live system)");
        print("\n");
        for (int i = 0; i < users_count(); i++) {
            const char *nm = users_name(i);
            print(nm);
            for (int k = str_len(nm); k < 10; k++) print(" ");
            print("uid "); print_dec((unsigned int)users_uid(nm));
            print(users_can_sudo(nm) ? "     sudo" : "          ");
            if (is_admin()) print(users_has_password(nm) ? "   password set" : "   no password yet");
            print("\n");
        }
        shell_prompt();
        return;
    }

    if (str_eq(line, "id") || starts_with(line, "id ")) {
        const char *name = line[2] ? line + 3 : session_user;
        if (!str_eq(name, "admin") && !users_exists(name)) { print("id: no such user\n"); }
        else print_id(name);
        shell_prompt();
        return;
    }

    if (starts_with(line, "chmod ")) {
        char *rest = line + 6;
        char *m = tok(&rest), *path = tok(&rest);
        unsigned int mode;
        if (!m || !path || !parse_octal(m, &mode)) {
            print("Usage: chmod <octal mode> <file>      e.g. chmod 640 notes.txt\n");
        } else if (has_slash(path)) {
            int r = vfs_chmod(path, mode);
            if (r < 0) { print("chmod: "); print_errno(r); }
        } else {
            int r = fs_chmod(path, mode);
            if (r != FS_OK) print_fs_error(r);
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "chown ")) {
        char *rest = line + 6;
        char *who = tok(&rest), *path = tok(&rest);
        int uid = who ? resolve_uid(who) : -1;
        if (!who || !path) {
            print("Usage: chown <user> <file>            (admin only)\n");
        } else if (uid < 0) {
            print("chown: unknown user\n");
        } else if (has_slash(path)) {
            int r = vfs_chown(path, uid, uid);
            if (r < 0) { print("chown: "); print_errno(r); }
        } else {
            int r = fs_chown(path, (unsigned int)uid);
            if (r != FS_OK) print_fs_error(r);
        }
        shell_prompt();
        return;
    }

    if (str_eq(line, "umask") || starts_with(line, "umask ")) {
        if (line[5]) {
            unsigned int m;
            if (parse_octal(line + 6, &m)) current->umask = (int)(m & 0777);
            else print("Usage: umask <octal>     e.g. umask 077\n");
        } else {
            print_octal4((unsigned int)current->umask); print("\n");
        }
        shell_prompt();
        return;
    }

    if (str_eq(line, "vls") || starts_with(line, "vls ")) {
        vfs_long_list(line[3] ? line + 4 : "/");
        shell_prompt();
        return;
    }

    if (str_eq(line, "ext2fstest")) {
        ext2_fstest();
        shell_prompt();
        return;
    }

    if (starts_with(line, "vcat ")) {                    /* print a file from the VFS (/home/..., /etc/...) */
        int fd = vfs_open(line + 5, O_RDONLY);
        if (fd < 0) { print("vcat: "); print_errno(fd); }
        else {
            char buf[129];
            int n;
            char last = '\n';
            while ((n = vfs_read(fd, buf, 128)) > 0) { buf[n] = '\0'; print(buf); last = buf[n - 1]; }
            if (n < 0) { print("vcat: "); print_errno(n); }
            else if (last != '\n') print("\n");
            vfs_close(fd);
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "vwrite ")) {                  /* vwrite <path> <text>: create or replace a file */
        char *rest = line + 7;
        char *path = tok(&rest);
        if (!path || !*rest) {
            print("Usage: vwrite <path> <text>      e.g. vwrite /home/alice/note.txt hello\n");
        } else {
            int fd = vfs_open_mode(path, O_CREAT | O_WRONLY | O_TRUNC, 0666);
            if (fd < 0) { print("vwrite: "); print_errno(fd); }
            else {
                int n = vfs_write(fd, rest, (unsigned int)str_len(rest));
                if (n < 0) { print("vwrite: "); print_errno(n); } else print("File written.\n");
                vfs_close(fd);
            }
        }
        shell_prompt();
        return;
    }

    if (starts_with(line, "vmkdir ")) {
        int r = vfs_mkdir(line + 7);
        if (r < 0) { print("vmkdir: "); print_errno(r); } else print("Directory created.\n");
        shell_prompt();
        return;
    }

    if (starts_with(line, "vrm ")) {                     /* delete a file or an empty directory */
        int r = vfs_unlink(line + 4);
        if (r == -21) r = vfs_rmdir(line + 4);           /* -EISDIR */
        if (r < 0) { print("vrm: "); print_errno(r); } else print("Removed.\n");
        shell_prompt();
        return;
    }

    if (str_eq(line, "ext2test")) {
        ext2_test();
        shell_prompt();
        return;
    }

    if (str_eq(line, "permtest")) {
        perm_selftest();
        shell_prompt();
        return;
    }

    if (str_eq(line, "whoami")) {
        print(session_user);
        print("\n");
        shell_prompt();
        return;
    }

    if (str_eq(line, "accounttest")) {
        users_selftest();
        shell_prompt();
        return;
    }

    if (str_eq(line, "format")) {
        print("This erases ALL files. Type 'format yes' to confirm.\n");
        shell_prompt();
        return;
    }

    if (str_eq(line, "format yes")) {
        int r = fs_format();
        if (r == FS_OK) {
            print("Filesystem formatted.\n");
        } else {
            print_fs_error(r);
        }
        shell_prompt();
        return;
    }

    if (str_eq(line, "reboot")) {
        print("Rebooting...\n");
        do_reboot();
        return;
    }

    if (str_eq(line, "poweroff")) {
        print("Powering off...\n");
        do_poweroff();
        return;
    }

    if (run_program(line)) {
        shell_prompt();
        return;
    }

    print("Unknown command: ");
    print(line);
    print("\n");
    shell_prompt();
}
