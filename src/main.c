#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_ARGS 64
#define MAX_CMDS 16 /* max commands in one pipeline: a | b | c ... */

/* Return values of run_builtin() */
#define NOT_BUILTIN 0
#define BUILTIN_DONE 1
#define BUILTIN_EXIT -1

/* One parsed command: the program + its args + where its stdin/stdout go.
 * Pipes will later be an array of these. */
struct command {
    char *argv[MAX_ARGS]; /* NULL-terminated, ready for execvp */
    int argc;
    char *in_file;        /* file for <, or NULL */
    char *out_file;       /* file for > or >>, or NULL */
    int append;           /* 1 for >>, 0 for > */
};

/* Set by main around getline(), read by the signal handler.
 * volatile sig_atomic_t = safe to touch from a signal handler. */
static volatile sig_atomic_t at_prompt = 0;

static void sigint_handler(int sig)
{
    (void)sig;
    /* Only write() here: printf is not async-signal-safe. */
    write(STDOUT_FILENO, "\n", 1);
    if (at_prompt)
        write(STDOUT_FILENO, "mshell> ", 8);
}

/* Ctrl+C must not kill the shell itself, only the running child. */
static void setup_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigint_handler;
    sa.sa_flags = SA_RESTART; /* resume getline() instead of failing with EINTR */
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
}

/* Split line on spaces/tabs into argv. Modifies line in place (strtok
 * writes '\0' over separators), so argv points into line. */
static int parse_line(char *line, char **argv)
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

/* Split argv at every "|" into cmds[0], cmds[1], ...
 * The strings are not copied: cmds[i].argv points into the same line.
 * Returns the number of commands, or -1 on syntax error. */
static int split_pipeline(char **argv, int argc, struct command *cmds)
{
    int n = 0;        /* index of the command being filled */
    cmds[0].argc = 0;

    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "|") == 0) {
            cmds[n].argv[cmds[n].argc] = NULL; /* close current command */
            n++;
            if (n == MAX_CMDS) {
                fprintf(stderr, "mshell: too many commands in pipeline\n");
                return -1;
            }
            cmds[n].argc = 0;               /* start the next one */
            continue;
        }
        cmds[n].argv[cmds[n].argc] = argv[i];
        cmds[n].argc++;
    }
    cmds[n].argv[cmds[n].argc] = NULL;      /* close the last command */
    n++;                                    /* index -> count */

    /* "| ls", "ls |", "ls | | wc" all leave an empty command */
    if (n > 1) {
        for (int i = 0; i < n; i++) {
            if (cmds[i].argc == 0) {
                fprintf(stderr, "mshell: syntax error near '|'\n");
                return -1;
            }
        }
    }

    return n;
}

/* Pull <, >, >> and their filenames out of cmd->argv so the program never
 * sees them. Returns 0 on success, -1 on syntax error (operator with no file). */
static int parse_redirections(struct command *cmd)
{
    int cmd_end = cmd->argc; /* index of the first operator = end of the command */

    cmd->in_file = NULL;
    cmd->out_file = NULL;
    cmd->append = 0;

    for (int i = 0; i < cmd->argc; i++) {
        int is_in = strcmp(cmd->argv[i], "<") == 0;
        int is_out = strcmp(cmd->argv[i], ">") == 0;
        int is_append = strcmp(cmd->argv[i], ">>") == 0;

        if (!is_in && !is_out && !is_append)
            continue;

        /* "ls >" with nothing after: argv[i + 1] is the NULL terminator */
        if (cmd->argv[i + 1] == NULL) {
            fprintf(stderr, "mshell: syntax error: missing file after '%s'\n",
                    cmd->argv[i]);
            return -1;
        }

        if (i < cmd_end)
            cmd_end = i;

        if (is_in) {
            cmd->in_file = cmd->argv[i + 1];
        } else {
            cmd->out_file = cmd->argv[i + 1];
            cmd->append = is_append;
        }

        i++; /* skip the filename */
    }

    /* Cut argv at the first operator */
    cmd->argv[cmd_end] = NULL;
    cmd->argc = cmd_end;
    return 0;
}

/* Builtins run inside the shell process (no fork): cd must change the
 * shell's own directory, a child's chdir would be lost when it exits. */
static int run_builtin(struct command *cmd)
{
    if (strcmp(cmd->argv[0], "exit") == 0)
        return BUILTIN_EXIT; /* main breaks the loop so it can clean up */

    if (strcmp(cmd->argv[0], "cd") == 0) {
        const char *dir = cmd->argv[1];
        if (dir == NULL)
            dir = getenv("HOME");
        if (chdir(dir) != 0)
            perror("cd");
        return BUILTIN_DONE;
    }

    return NOT_BUILTIN;
}

/* Called in the child only, so the shell keeps its own stdin/stdout.
 * On failure the child exits; the shell is unaffected. */
static void apply_redirections(const struct command *cmd)
{
    if (cmd->in_file != NULL) {
        int fd = open(cmd->in_file, O_RDONLY);
        if (fd < 0) {
            perror(cmd->in_file);
            exit(1);
        }
        dup2(fd, STDIN_FILENO); /* fd 0 now points to the file */
        close(fd);              /* the copy at fd 0 is enough */
    }

    if (cmd->out_file != NULL) {
        /* > truncates the file, >> adds to the end */
        int flags = O_WRONLY | O_CREAT | (cmd->append ? O_APPEND : O_TRUNC);
        int fd = open(cmd->out_file, flags, 0644);
        if (fd < 0) {
            perror(cmd->out_file);
            exit(1);
        }
        dup2(fd, STDOUT_FILENO);
        close(fd);
    }
}

/* Run cmds[0] | cmds[1] | ... | cmds[n-1]. Works for n == 1 too (no pipe).
 * All children are started first, then waited for: they must run at the
 * same time, or a writer can block forever on a full pipe. */
static void execute_pipeline(struct command *cmds, int n)
{
    pid_t pids[MAX_CMDS];
    int started = 0;  /* how many children were forked */
    int prev_read = -1; /* read end of the previous pipe, -1 for the first cmd */

    for (int i = 0; i < n; i++) {
        int fds[2] = {-1, -1};
        int has_next = (i < n - 1); /* last command writes to the terminal */

        if (has_next && pipe(fds) < 0) {
            perror("pipe");
            break;
        }

        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            if (has_next) {
                close(fds[0]);
                close(fds[1]);
            }
            break;
        }

        if (pid == 0) {
            /* Child: restore default Ctrl+C so it kills the program */
            signal(SIGINT, SIG_DFL);

            /* stdin from the previous command's pipe */
            if (prev_read != -1) {
                dup2(prev_read, STDIN_FILENO);
                close(prev_read);
            }

            /* stdout into the next command's pipe */
            if (has_next) {
                dup2(fds[1], STDOUT_FILENO);
                close(fds[0]); /* this child never reads its own pipe */
                close(fds[1]);
            }

            /* After the pipe dup2s, so a file wins: "ls > f | wc" writes to f */
            apply_redirections(&cmds[i]);

            execvp(cmds[i].argv[0], cmds[i].argv);
            perror(cmds[i].argv[0]); /* only reached if exec failed */
            exit(1);
        }

        /* Parent */
        pids[started++] = pid;

        /* The child has its own copy now; keeping ours open would stop the
         * reader from ever getting EOF. */
        if (prev_read != -1)
            close(prev_read);

        if (has_next) {
            close(fds[1]);       /* parent never writes */
            prev_read = fds[0];  /* next command reads from here */
        }
    }

    /* If we broke out early, the last read end may still be open */
    if (prev_read != -1 && started < n)
        close(prev_read);

    for (int i = 0; i < started; i++)
        waitpid(pids[i], NULL, 0);
}

int main(void)
{
    char *line = NULL; /* getline allocates and grows this */
    size_t cap = 0;
    ssize_t len;

    setup_signals();

    while (1) {
        printf("mshell> ");
        fflush(stdout); /* no '\n', so flush manually */

        at_prompt = 1;
        len = getline(&line, &cap, stdin);
        at_prompt = 0;

        if (len == -1) { /* Ctrl+D (EOF) */
            printf("\n");
            break;
        }

        if (len > 0 && line[len - 1] == '\n')
            line[len - 1] = '\0';

        char *argv[MAX_ARGS];
        int argc = parse_line(line, argv);

        struct command cmds[MAX_CMDS];
        int n = split_pipeline(argv, argc, cmds);
        if (n < 0)
            continue;

        /* Redirections are per command: "cat < in | sort > out" */
        int bad = 0;
        for (int i = 0; i < n; i++) {
            if (parse_redirections(&cmds[i]) != 0) {
                bad = 1;
                break;
            }
            /* "ls | > out": the command is empty once the redirection is gone */
            if (n > 1 && cmds[i].argc == 0) {
                fprintf(stderr, "mshell: syntax error near '|'\n");
                bad = 1;
                break;
            }
        }
        if (bad)
            continue;

        if (n == 1 && cmds[0].argc == 0) /* empty line or only redirections */
            continue;

        /* Builtins only when alone. In bash, "cd /tmp | ls" runs cd in a
         * child, so the shell's directory doesn't change anyway. */
        if (n == 1) {
            int builtin = run_builtin(&cmds[0]);
            if (builtin == BUILTIN_EXIT)
                break;
            if (builtin == BUILTIN_DONE)
                continue;
        }

        execute_pipeline(cmds, n);
    }

    free(line);
    return 0;
}
