#include "ulib.h"

int main(void) {
    int fds[2];
    if (pipe(fds) < 0) return fail("pipetest", "pipe failed");

    int pid = fork();
    if (pid < 0) return fail("pipetest", "fork failed");
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);                   /* stdout now goes into the pipe */
        close(fds[1]);
        puts("ping through a pipe");
        exit(0);
    }

    close(fds[1]);
    char buf[64];
    int total = 0, n;
    while ((n = read(fds[0], buf + total, (uint)(63 - total))) > 0) total += n;   /* until the writer is gone */
    buf[total] = 0;
    close(fds[0]);

    int st = 0;
    waitpid(pid, &st, 0);
    const char *want = "ping through a pipe";
    if (total != (int)strlen(want)) return fail("pipetest", "wrong length");
    for (int i = 0; i < total; i++) if (buf[i] != want[i]) return fail("pipetest", "wrong data");
    if (st != 0) return fail("pipetest", "child failed");
    puts("pipetest: ok\n");
    return 0;
}
