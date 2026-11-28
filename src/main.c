#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_ARGS 64   /* max words in one command */
#define MAX_TOKENS 256 /* max tokens in one line */
#define MAX_CMDS 16   /* max commands in one pipeline: a | b | c ... */

/* Return values of run_builtin() */
#define NOT_BUILTIN 0
#define BUILTIN_DONE 1
#define BUILTIN_EXIT -1

/* ---------- tokens ---------- */

/* What a token is. Quoting decides this, not the text: "|" in quotes is
 * a plain word, | without quotes is the pipe operator. */
enum token_type {
    T_WORD,
    T_PIPE,   /* |  */
    T_AND,    /* && */
    T_OR,     /* || */
    T_SEMI,   /* ;  */
    T_IN,     /* <  */
    T_OUT,    /* >  */
    T_APPEND, /* >> */
};

struct token {
    enum token_type type;
    char *text; /* the word for T_WORD, the operator itself otherwise */
};

/* One parsed command: the program + its args + where its stdin/stdout go. */
struct command {
    char *argv[MAX_ARGS]; /* NULL-terminated, ready for execvp */
    int argc;
    char *in_file;        /* file for <, or NULL */
    char *out_file;       /* file for > or >>, or NULL */
    int append;           /* 1 for >>, 0 for > */
};

/* Exit status of the last command, read by $? and by && / ||. */
static int last_status = 0;

/* Set by main around getline(), read by the signal handler.
 * volatile sig_atomic_t = safe to touch from a signal handler. */
static volatile sig_atomic_t at_prompt = 0;

/* ---------- signals ---------- */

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

/* ---------- tokenizer ---------- */

/* Placeholder the tokenizer writes for $?. \x01 never appears in typed text. */
#define STATUS_MARK "\x01\x01\x01"

/* Replace each STATUS_MARK in s with the current last_status, in place.
 * The number is at most 3 digits, so the string never grows. */
static void expand_status(char *s)
{
    char *r = s; /* read position */
    char *w = s; /* write position, always <= r */

    while (*r != '\0') {
        if (strncmp(r, STATUS_MARK, 3) == 0) {
            /* Format into a separate buffer: sprintf straight into w would
             * also write a '\0', which can land on r[3], a byte not read yet. */
            char num[4];
            int k = sprintf(num, "%d", last_status);
            memcpy(w, num, k);
            w += k;
            r += 3;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

/* If line starts with an operator, return its type and set *len to its
 * length. Otherwise return T_WORD. Two-char operators are checked first,
 * so ">>" is not read as ">" ">". */
static enum token_type match_operator(const char *p, int *len)
{
    *len = 2;
    if (strncmp(p, "&&", 2) == 0) return T_AND;
    if (strncmp(p, "||", 2) == 0) return T_OR;
    if (strncmp(p, ">>", 2) == 0) return T_APPEND;

    *len = 1;
    if (*p == '|') return T_PIPE;
    if (*p == ';') return T_SEMI;
    if (*p == '<') return T_IN;
    if (*p == '>') return T_OUT;

    *len = 0;
    return T_WORD;
}

/* Split line into tokens. Handles:
 *   - spaces/tabs between words
 *   - operators with or without spaces: "ls|wc" == "ls | wc"
 *   - 'single quotes': everything inside is literal
 *   - "double quotes": literal except $?
 *   - $? outside single quotes is marked, see expand_status()
 * Words are written into buf (the caller makes it big enough), so tokens
 * point into buf. Returns the token count, or -1 on error. */
static int tokenize(const char *line, char *buf, struct token *tokens)
{
    int n = 0;
    const char *p = line;
    char *out = buf;

    while (1) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '\0')
            break;

        if (n == MAX_TOKENS) {
            fprintf(stderr, "mshell: too many tokens\n");
            return -1;
        }

        /* Operator? Only outside quotes, which is the case here because
         * we are at the start of a token. */
        int len;
        enum token_type type = match_operator(p, &len);
        if (type != T_WORD) {
            tokens[n].type = type;
            tokens[n].text = out;
            memcpy(out, p, len);
            out[len] = '\0';
            out += len + 1;
            p += len;
            n++;
            continue;
        }

        /* A word: read until an unquoted space or operator.
         * Quotes can be in the middle: he"llo wor"ld is one word. */
        tokens[n].type = T_WORD;
        tokens[n].text = out;
        char quote = 0; /* 0, '\'' or '"': which quote we are inside */

        while (*p != '\0') {
            if (quote == 0) {
                int oplen;
                if (*p == ' ' || *p == '\t' ||
                    match_operator(p, &oplen) != T_WORD)
                    break; /* end of word */
                if (*p == '\'' || *p == '"') {
                    quote = *p++; /* opening quote is not copied */
                    continue;
                }
            } else if (*p == quote) {
                quote = 0;        /* closing quote is not copied */
                p++;
                continue;
            }

            /* $? (outside single quotes) can't be expanded yet: in
             * "false ; echo $?" the status changes after tokenizing.
             * Leave 3 marker bytes (room for 0..255) and let
             * expand_status() fill them in right before the command runs. */
            if (quote != '\'' && p[0] == '$' && p[1] == '?') {
                memcpy(out, STATUS_MARK, 3);
                out += 3;
                p += 2;
                continue;
            }

            *out++ = *p++;
        }

        if (quote != 0) {
            fprintf(stderr, "mshell: syntax error: unclosed %c\n", quote);
            return -1;
        }

        *out++ = '\0';
        n++;
    }

    return n;
}

/* ---------- parsing a pipeline ---------- */

static void syntax_error(const char *near)
{
    fprintf(stderr, "mshell: syntax error near '%s'\n", near);
}

/* Turn tokens[start..end) into cmds[0] | cmds[1] | ...
 * Handles | and the redirections < > >> of each command.
 * Returns the number of commands, or -1 on syntax error. */
static int build_pipeline(struct token *tokens, int start, int end,
                          struct command *cmds)
{
    int n = 0;
    struct command *cmd = &cmds[0];
    memset(cmd, 0, sizeof(*cmd));

    /* This pipeline runs now, so $? has its final value */
    for (int i = start; i < end; i++)
        if (tokens[i].type == T_WORD)
            expand_status(tokens[i].text);

    for (int i = start; i < end; i++) {
        struct token *t = &tokens[i];

        switch (t->type) {
        case T_WORD:
            if (cmd->argc == MAX_ARGS - 1) {
                fprintf(stderr, "mshell: too many arguments\n");
                return -1;
            }
            cmd->argv[cmd->argc++] = t->text;
            break;

        case T_IN:
        case T_OUT:
        case T_APPEND:
            /* the next token must be a filename */
            if (i + 1 >= end || tokens[i + 1].type != T_WORD) {
                syntax_error(t->text);
                return -1;
            }
            if (t->type == T_IN) {
                cmd->in_file = tokens[i + 1].text;
            } else {
                cmd->out_file = tokens[i + 1].text;
                cmd->append = (t->type == T_APPEND);
            }
            i++; /* skip the filename */
            break;

        case T_PIPE:
            /* "| ls" or "ls | | wc": nothing before this | */
            if (cmd->argc == 0) {
                syntax_error("|");
                return -1;
            }
            cmd->argv[cmd->argc] = NULL;
            n++;
            if (n == MAX_CMDS) {
                fprintf(stderr, "mshell: too many commands in pipeline\n");
                return -1;
            }
            cmd = &cmds[n];
            memset(cmd, 0, sizeof(*cmd));
            break;

        default:
            /* ; && || never reach here: run_line splits on them first */
            break;
        }
    }

    cmd->argv[cmd->argc] = NULL;
    n++;

    /* "ls |": the last command is empty. A single command with only
     * redirections ("> f") is allowed and does nothing. */
    if (n > 1 && cmd->argc == 0) {
        syntax_error("|");
        return -1;
    }

    return n;
}

/* ---------- builtins ---------- */

/* Shell builtins run inside the shell process (no fork): cd must change
 * the shell's own directory, a child's chdir would be lost when it exits. */
static int run_builtin(struct command *cmd)
{
    if (strcmp(cmd->argv[0], "exit") == 0) {
        /* exit [n]: with no n, exit with the last command's status */
        if (cmd->argv[1] != NULL)
            last_status = atoi(cmd->argv[1]) & 0xff; /* exit codes are 0..255 */
        return BUILTIN_EXIT; /* main breaks the loop so it can clean up */
    }

    if (strcmp(cmd->argv[0], "cd") == 0) {
        const char *dir = cmd->argv[1];
        if (dir == NULL)
            dir = getenv("HOME");
        if (chdir(dir) != 0) {
            perror("cd");
            last_status = 1;
        } else {
            last_status = 0;
        }
        return BUILTIN_DONE;
    }

    return NOT_BUILTIN;
}

/* My own commands. They only print, so they run in the child like a normal
 * program, which means pipes and redirection work on them for free:
 * "github > link.txt", "help | grep gpa". */
struct info_command {
    const char *name;
    const char *help; /* one line for the help command */
    const char *text; /* what the command prints */
};

static const struct info_command info_commands[] = {
    {"github",   "Muhammed's GitHub profile",
                 "Muhammed's GitHub profile: https://github.com/mmaher32\n"},
    {"linkedin", "Muhammed's LinkedIn profile",
                 "Muhammed's LinkedIn profile: https://www.linkedin.com/in/muhammed-maher/\n"},
    {"gpa",      "Muhammed's GPA",
                 "Muhammed's GPA: 3.4\n"},
    {"year",     "Muhammed's college status",
                 "4th year, Computer Science, Banha University (graduating 2027)\n"},
};

#define INFO_COUNT (int)(sizeof(info_commands) / sizeof(info_commands[0]))

static void print_help(void)
{
    printf("mshell builtins:\n");
    printf("  cd [dir]    change directory ($HOME if no dir)\n");
    printf("  exit [n]    leave the shell with status n\n");
    printf("  help        show this list\n");
    for (int i = 0; i < INFO_COUNT; i++)
        printf("  %-11s %s\n", info_commands[i].name, info_commands[i].help);
}

/* Called in the child before execvp. If the command is one of mine, run it
 * and exit the child. Otherwise return and let execvp run the program. */
static void run_child_builtin(const struct command *cmd)
{
    if (strcmp(cmd->argv[0], "help") == 0) {
        print_help();
        exit(0);
    }

    for (int i = 0; i < INFO_COUNT; i++) {
        if (strcmp(cmd->argv[0], info_commands[i].name) == 0) {
            fputs(info_commands[i].text, stdout);
            exit(0); /* exit() flushes stdout */
        }
    }
}

/* ---------- running ---------- */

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

/* Turn a waitpid() status into a shell exit status, like bash:
 * normal exit -> its code, killed by a signal -> 128 + signal number
 * (Ctrl+C = SIGINT = 2 -> 130). */
static int decode_status(int status)
{
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return 1;
}

/* Run cmds[0] | cmds[1] | ... | cmds[n-1]. Works for n == 1 too (no pipe).
 * All children are started first, then waited for: they must run at the
 * same time, or a writer can block forever on a full pipe.
 * Sets last_status to the status of the LAST command, like bash. */
static void execute_pipeline(struct command *cmds, int n)
{
    pid_t pids[MAX_CMDS];
    int started = 0;    /* how many children were forked */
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

            run_child_builtin(&cmds[i]); /* returns only if not one of mine */

            execvp(cmds[i].argv[0], cmds[i].argv);
            /* Only reached if exec failed. 127 = "command not found", like bash */
            fprintf(stderr, "mshell: %s: command not found\n", cmds[i].argv[0]);
            exit(127);
        }

        /* Parent */
        pids[started++] = pid;

        /* The child has its own copy now; keeping ours open would stop the
         * reader from ever getting EOF. */
        if (prev_read != -1) {
            close(prev_read);
            prev_read = -1;
        }

        if (has_next) {
            close(fds[1]);      /* parent never writes */
            prev_read = fds[0]; /* next command reads from here */
        }
    }

    /* If we broke out early, the last read end may still be open */
    if (prev_read != -1)
        close(prev_read);

    if (started < n)
        last_status = 1; /* pipe or fork failed */

    for (int i = 0; i < started; i++) {
        int status;
        waitpid(pids[i], &status, 0);
        if (i == n - 1)
            last_status = decode_status(status);
    }
}

/* ---------- a whole line: a ; b && c || d ---------- */

static int is_separator(enum token_type t)
{
    return t == T_SEMI || t == T_AND || t == T_OR;
}

/* Run every pipeline in the line, honoring ; && ||.
 * Returns 1 if the shell should exit, 0 otherwise. */
static int run_line(struct token *tokens, int ntok)
{
    /* Check the whole line before running anything, like bash:
     * "ls ; && pwd" must not run ls and then complain. */
    for (int i = 0; i < ntok; i++) {
        if (!is_separator(tokens[i].type))
            continue;
        int empty_before = (i == 0 || is_separator(tokens[i - 1].type));
        int empty_after = (i == ntok - 1);
        /* a trailing ; is fine ("ls ;"), a trailing && or || is not */
        if (empty_before || (empty_after && tokens[i].type != T_SEMI)) {
            syntax_error(tokens[i].text);
            last_status = 2;
            return 0;
        }
    }

    int start = 0;
    enum token_type prev_sep = T_SEMI; /* the first pipeline always runs */

    while (start < ntok) {
        /* find the end of this pipeline */
        int end = start;
        while (end < ntok && !is_separator(tokens[end].type))
            end++;

        /* && runs only after success, || only after failure, ; always.
         * Skipping does not change last_status, so in
         * "false && a || b", b still runs. */
        int run = (prev_sep == T_SEMI) ||
                  (prev_sep == T_AND && last_status == 0) ||
                  (prev_sep == T_OR && last_status != 0);

        if (run) {
            struct command cmds[MAX_CMDS];
            int n = build_pipeline(tokens, start, end, cmds);

            if (n < 0) {
                last_status = 2; /* bash uses 2 for syntax errors */
            } else if (n == 1 && cmds[0].argc == 0) {
                /* only redirections, like "> f": nothing to run */
            } else {
                int builtin = (n == 1) ? run_builtin(&cmds[0]) : NOT_BUILTIN;
                if (builtin == BUILTIN_EXIT)
                    return 1;
                if (builtin == NOT_BUILTIN)
                    execute_pipeline(cmds, n);
            }
        }

        if (end == ntok)
            break;
        prev_sep = tokens[end].type;
        start = end + 1;
    }

    return 0;
}

/* ---------- main ---------- */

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

        /* Each input char gives at most 2 bytes in buf (a char + its '\0',
         * or "$?" -> 3 marker bytes), so 2 * len + 16 is always enough. */
        char *buf = malloc(2 * len + 16);
        if (buf == NULL) {
            perror("malloc");
            break;
        }

        struct token tokens[MAX_TOKENS];
        int ntok = tokenize(line, buf, tokens);

        int should_exit = 0;
        if (ntok < 0)
            last_status = 2;
        else
            should_exit = run_line(tokens, ntok);

        free(buf);
        if (should_exit)
            break;
    }

    free(line);
    return last_status;
}
