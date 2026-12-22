#include "ulib.h"

static int value = 100;

int main(void) {
    int pid = fork();
    if (pid < 0) return fail("forktest", "fork failed");
    if (pid == 0) {
        value = 999;                       /* only the child's copy changes */
        exit(7);
    }
    int st = 0;
    int w = waitpid(pid, &st, 0);
    if (w != pid) return fail("forktest", "waitpid returned the wrong pid");
    if (((st >> 8) & 0xFF) != 7 || (st & 0x7F) != 0) return fail("forktest", "wrong exit status");
    if (value != 100) return fail("forktest", "child changed the parent's memory");
    if (waitpid(-1, &st, 0) != -10) return fail("forktest", "no children should give ECHILD");
    puts("forktest: ok\n");
    return 0;
}
