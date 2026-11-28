# mshell

A Unix shell written from scratch in C, with a few builtins of my own. Built to understand how shells work underneath: processes, file descriptors, pipes, and signals.

```
$ make run
mshell> ls -la | grep main | wc -l
mshell> sort < names.txt > sorted.txt
mshell> echo "hello   world" >> log.txt
mshell> make && ./app || echo "failed with $?"
mshell> cd /tmp ; pwd
mshell> github
https://github.com/mmaher32
mshell> exit
```

## Features

- **Running programs**: `fork` + `execvp` + `waitpid`, with programs found through `PATH`.
- **Pipes**: any number of commands, `a | b | c`, all running at the same time.
- **Redirection**: `<`, `>`, `>>`, per command and combined with pipes: `cat < in | sort > out`.
- **Command lists**: `;` always runs the next command, `&&` only after success, `||` only after failure.
- **Exit status**: `$?`, with bash's conventions: `127` for command not found, `128 + n` for a program killed by signal `n`, `2` for syntax errors.
- **Quotes**: `'single'` is fully literal, `"double"` keeps spaces and expands `$?`. Operators don't need spaces: `ls|wc -l`, `sort<in>out`.
- **Syntax errors**: `| ls`, `ls |`, `ls && `, `; ;`, `ls >`, unclosed quotes. The whole line is checked before anything runs.
- **Signals**: `Ctrl+C` stops the running program, not the shell. At the prompt it prints a new prompt.
- **Builtins**: `cd` (with no argument it goes to `$HOME`), `exit [n]`, `help`.
- **My own commands**: `github`, `linkedin`, `gpa`, `year`. They work with pipes and redirection like any program: `github > link.txt`.
- **No memory leaks**: checked with `valgrind`.

## Build

Needs Linux (or any POSIX system), `gcc`, and `make`.

```bash
make        # build
make run    # build if needed, then start the shell
make clean  # remove the binary
```

## How it works

1. **Read** a line with `getline`, which allocates and grows the buffer itself.
2. **Tokenize** it with a small state machine that tracks whether it's inside quotes. Each token is a word or an operator (`| && || ; < > >>`). Quoting decides which one, so `"|"` is a plain word.
3. **Check** the whole line for syntax errors before running anything.
4. **Split** the line at `;`, `&&`, and `||` into pipelines. Each one runs or is skipped depending on the operator before it and the last exit status.
5. **Build** each pipeline: split at `|` into commands, and pull each command's redirections out of its arguments. `$?` is expanded here, right before the pipeline runs, so `false ; echo $?` prints `1`.
6. **Shell builtins** (`cd`, `exit`) run inside the shell process. `cd` can't be a separate program, because a child's working directory dies with the child.
7. **Everything else** runs in children. For each command the shell creates a `pipe` to the next one and `fork`s. The child connects its stdin and stdout to the pipes with `dup2`, applies its file redirections, and then `execvp`s. The shell closes its copies of the pipe ends right away. Otherwise the reader would never see EOF and the pipeline would hang. It starts all children before waiting for any, so a writer never blocks on a full pipe with no reader running.
8. **My own commands** (`github`, `help`, ...) are checked in the child just before `execvp`. That's why they work with pipes and redirection for free.

## Not supported

Environment variables (`$HOME`, `export`), background jobs (`&`), job control (`Ctrl+Z`, `fg`), history and arrow keys, escape characters (`\`), and globbing (`*.c`, which the shell passes through as is).
