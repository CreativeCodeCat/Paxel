#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "proc.h"
#include "ui.h"

/* The only place external programs are started.
 * fork -> child: redirect output, chdir, setenv, execvp -> parent keeps the pid. */
pid_t start_cmd(const char *cwd, char *const argv[], const char *const envs[],
                const char *stdout_path, const char *log_path)
{
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "paxel: fork: %s\n", strerror(errno));
        return -1;
    }

    if (pid == 0) {
        /* child: only prepare the environment and replace the process image */
        if (log_path) {
            int fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0)
                _exit(127);
            close(fd);
        } else if (stdout_path) {
            int fd = open(stdout_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0)
                _exit(127);
            close(fd);
        }
        if (cwd && chdir(cwd) < 0) {
            fprintf(stderr, "paxel: chdir %s: %s\n", cwd, strerror(errno));
            _exit(127);
        }
        if (envs) {
            for (size_t i = 0; envs[i]; i++) {
                const char *eq = strchr(envs[i], '=');
                if (!eq) {
                    fprintf(stderr, "paxel: bad environment entry '%s'\n", envs[i]);
                    _exit(127);
                }
                char key[256];
                size_t klen = (size_t)(eq - envs[i]);
                if (klen >= sizeof key) _exit(127);
                memcpy(key, envs[i], klen);
                key[klen] = '\0';
                if (setenv(key, eq + 1, 1) < 0) _exit(127);
            }
        }

        execvp(argv[0], argv);
        fprintf(stderr, "paxel: exec %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    return pid;
}

/* Non-blocking check. Returns 1 once the child has been reaped (ok is set to
 * 1 if it exited with status 0), 0 while it is still running. */
int poll_cmd(pid_t pid, int *ok)
{
    int status = 0;
    pid_t r = waitpid(pid, &status, WNOHANG);
    if (r == 0)
        return 0;
    if (r < 0) {
        *ok = 0;
        return 1;
    }
    *ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    return 1;
}

static int spawn(const char *cwd, char *const argv[], const char *const envs[],
                 const char *stdout_path, const char *log_path)
{
    pid_t pid = start_cmd(cwd, argv, envs, stdout_path, log_path);
    if (pid < 0)
        return -1;

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            fprintf(stderr, "paxel: waitpid: %s\n", strerror(errno));
            return -1;
        }
    }

    if (WIFEXITED(status))
        return WEXITSTATUS(status) == 0 ? 0 : -1;
    if (WIFSIGNALED(status))
        fprintf(stderr, "paxel: %s killed by signal %d\n", argv[0], WTERMSIG(status));
    return -1;
}

int run_cmd(const char *cwd, char *const argv[], const char *const envs[])
{
    return spawn(cwd, argv, envs, NULL, NULL);
}

int run_cmd_io(const char *cwd, char *const argv[], const char *const envs[],
               const char *stdout_path)
{
    return spawn(cwd, argv, envs, stdout_path, NULL);
}

int run_cmd_log(const char *cwd, char *const argv[], const char *const envs[],
                const char *log_path)
{
    return spawn(cwd, argv, envs, NULL, log_path);
}

void print_log_tail(const char *path, int lines)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return;

    char **ring = calloc((size_t)lines, sizeof *ring);
    char buf[4096];
    long count = 0;
    if (!ring) {
        fclose(f);
        return;
    }
    while (fgets(buf, sizeof buf, f)) {
        free(ring[count % lines]);
        ring[count % lines] = strdup(buf);
        count++;
    }
    fclose(f);

    long start = count > lines ? count - lines : 0;
    fprintf(stderr, "%s----- last lines of %s -----%s\n", col_dim, path, col_reset);
    for (long i = start; i < count; i++)
        fputs(ring[i % lines], stderr);
    for (int i = 0; i < lines; i++)
        free(ring[i]);
    free(ring);
}
