#include <stdio.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <spawn.h>
#include <time.h>
extern char **environ;
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pid_t pid;
    if (posix_spawn(&pid, argv[1], NULL, NULL, &argv[1], environ) != 0) return 3;
    int status = 0;
    struct rusage ru;
    wait4(pid, &status, 0, &ru);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long long ns = (t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec);
    printf("%d,%lld,%ld\n", WEXITSTATUS(status), ns, ru.ru_maxrss * 1024L);
    return 0;
}
