#include "ulib.h"

/* The child spins forever in user mode. The parent can only continue if the
   kernel takes the CPU away from the child (preemption). */

int main(void) {
    int fds[2];
    if (pipe(fds) < 0) return fail("spin", "pipe failed");

    int pid = fork();
    if (pid < 0) return fail("spin", "fork failed");
    if (pid == 0) {
        close(fds[0]);
        write(fds[1], "x", 1);
        for (;;) { }                       /* never calls the kernel again */
    }

    close(fds[1]);
    char c;
    if (read(fds[0], &c, 1) != 1) return fail("spin", "child did not start");

    uint t0 = now_ms();
    nanosleep_ms(100);                     /* the child is spinning now; we must be woken by the clock */
    if (now_ms() - t0 < 90) return fail("spin", "slept too short");

    if (kill(pid, 9) != 0) return fail("spin", "kill failed");
    int st = 0;
    if (waitpid(pid, &st, 0) != pid) return fail("spin", "waitpid failed");
    if ((st & 0x7F) != 9) return fail("spin", "child was not killed by signal 9");
    puts("spin: ok\n");
    return 0;
}
