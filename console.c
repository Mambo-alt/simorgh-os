#include "console.h"
#include "screen.h"
#include "proc.h"
#include "kerrno.h"

#define LINE_MAX_LEN 255
#define READY_SIZE   1024

static char         line[LINE_MAX_LEN + 1];
static int          line_len = 0;
static char         ready[READY_SIZE];
static unsigned int ready_head = 0, ready_count = 0;
static int          foreground_pid = 0;
static char         input_chan;              /* address used as the sleep channel */

void console_set_foreground(int pid) {
    foreground_pid = pid;
    line_len = 0;
}

void console_input(const key_event_t *ev) {
    switch (ev->type) {
        case KEY_CHAR:
            if (line_len < LINE_MAX_LEN) {
                line[line_len++] = ev->ch;
                putchar(ev->ch);
            }
            break;

        case KEY_BACKSPACE:
            if (line_len > 0) {
                line_len--;
                putchar('\b');
            }
            break;

        case KEY_ENTER:
            putchar('\n');
            line[line_len++] = '\n';
            for (int i = 0; i < line_len && ready_count < READY_SIZE; i++) {
                ready[(ready_head + ready_count) % READY_SIZE] = line[i];
                ready_count++;
            }
            line_len = 0;
            proc_wakeup(&input_chan);
            break;

        case KEY_CTRL_C:
            print("^C\n");
            line_len = 0;
            if (foreground_pid > 0) proc_kill(foreground_pid, 2);
            break;

        default:
            break;
    }
}

int console_read(void *buf, unsigned int n) {
    char *dst = (char *)buf;
    if (n == 0) return 0;

    set_input_boundary();                    /* backspace must not erase program output */
    while (ready_count == 0) {
        if (proc_interrupted()) return -EINTR;
        proc_sleep(&input_chan);
    }

    unsigned int got = 0;
    while (got < n && ready_count > 0) {
        char c = ready[ready_head];
        ready_head = (ready_head + 1) % READY_SIZE;
        ready_count--;
        dst[got++] = c;
        if (c == '\n') break;                /* one line per read */
    }
    return (int)got;
}

int console_write(const void *buf, unsigned int n) {
    const char *src = (const char *)buf;
    char tmp[65];
    unsigned int done = 0;
    while (done < n) {
        unsigned int c = n - done;
        if (c > 64) c = 64;
        unsigned int m = 0;
        for (unsigned int i = 0; i < c; i++) {
            if (src[done + i] != '\0') tmp[m++] = src[done + i];
        }
        tmp[m] = '\0';
        print(tmp);
        done += c;
    }
    return (int)n;
}
