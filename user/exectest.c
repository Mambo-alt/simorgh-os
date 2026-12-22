#include "ulib.h"

int main(void) {
    int pid = fork();
    if (pid < 0) return fail("exectest", "fork failed");
    if (pid == 0) {
        char *args[] = { "hello", "from", "execve", 0 };
        char *env[] = { 0 };
        execve("/bin/hello", args, env);
        exit(99);                          /* only reached when execve fails */
    }
    int st = 0;
    if (waitpid(pid, &st, 0) != pid) return fail("exectest", "waitpid failed");
    if (st != 0) return fail("exectest", "the executed program did not exit with 0");
    puts("exectest: ok\n");
    return 0;
}
