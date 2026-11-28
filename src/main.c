#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_ARGS 64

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

/* fork, set up the child, exec the program, wait for it. */
static void execute(const struct command *cmd)
{
    pid_t pid = fork();

    if (pid < 0) {
        perror("fork");
        return;
    }

    if (pid == 0) {
        /* Child: restore default Ctrl+C so it kills the program */
        signal(SIGINT, SIG_DFL);
        apply_redirections(cmd);
        execvp(cmd->argv[0], cmd->argv);
        /* Only reached if exec failed */
        perror("mshell");
        exit(1);
    }

    waitpid(pid, NULL, 0);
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

        struct command cmd;
        cmd.argc = parse_line(line, cmd.argv);

        if (parse_redirections(&cmd) != 0)
            continue;

        if (cmd.argc == 0) /* empty line or only redirections */
            continue;

        int builtin = run_builtin(&cmd);
        if (builtin == BUILTIN_EXIT)
            break;
        if (builtin == BUILTIN_DONE)
            continue;

        execute(&cmd);
    }

    free(line);
    return 0;
}
