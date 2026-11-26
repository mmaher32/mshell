#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_ARGS 64

static volatile sig_atomic_t at_prompt = 0;

static void sigint_handler(int sig)
{
    (void)sig;
    write(STDOUT_FILENO, "\n", 1);
    if (at_prompt)
        write(STDOUT_FILENO, "mshell> ", 8);
}

int parse_line(char *line, char **argv)
{
    int argc = 0;
    char *tok = strtok(line, " \t");

    while (tok != NULL && argc < MAX_ARGS - 1) {
        argv[argc] = tok;
        argc++;
        tok = strtok(NULL, " \t");
    }

    argv[argc] = NULL;
    return argc;
}

int main(void)
{
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigint_handler;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);

    while (1) {
        printf("mshell> ");
        fflush(stdout);

        at_prompt = 1;
        len = getline(&line, &cap, stdin);
        at_prompt = 0;

        if (len == -1) {
            printf("\n");
            break;
        }

        if (len > 0 && line[len - 1] == '\n')
            line[len - 1] = '\0';

        char *argv[MAX_ARGS];
        int argc = parse_line(line, argv);

        /* Pull out redirections (<, >, >>) so the program never sees them. */
        char *in_file = NULL;
        char *out_file = NULL;
        int append = 0;
        int cmd_end = argc; /* index of the first operator = end of the command */

        for (int i = 0; i < argc; i++) {
            int is_in = strcmp(argv[i], "<") == 0;
            int is_out = strcmp(argv[i], ">") == 0;
            int is_append = strcmp(argv[i], ">>") == 0;

            if (!is_in && !is_out && !is_append)
                continue;

            if (i < cmd_end)
                cmd_end = i;

            if (is_in) {
                in_file = argv[i + 1];
            } else {
                out_file = argv[i + 1];
                append = is_append;
            }

            i++; /* skip the filename */
        }

        argv[cmd_end] = NULL;
        argc = cmd_end;

        if (argc == 0)
            continue;

        if (strcmp(argv[0], "exit") == 0)
            break;

        if (strcmp(argv[0], "cd") == 0) {
            const char *dir = argv[1];
            if (dir == NULL)
                dir = getenv("HOME");
            if (chdir(dir) != 0)
                perror("cd");
            continue;
        }

        pid_t pid = fork();
        if (pid == 0) {
            signal(SIGINT, SIG_DFL);

            /* Redirect in the child only, so the shell keeps its own stdin/stdout. */
            if (in_file != NULL) {
                int fd = open(in_file, O_RDONLY);
                if (fd < 0) {
                    perror(in_file);
                    exit(1);
                }
                dup2(fd, STDIN_FILENO);
                close(fd);
            }

            if (out_file != NULL) {
                /* > truncates the file, >> adds to the end */
                int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
                int fd = open(out_file, flags, 0644);
                if (fd < 0) {
                    perror(out_file);
                    exit(1);
                }
                dup2(fd, STDOUT_FILENO);
                close(fd);
            }

            execvp(argv[0], argv);
            perror("mshell");
            exit(1);
        }

        waitpid(pid, NULL, 0);
    }

    free(line);
    return 0;
}
