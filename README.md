# mshell

A customized Unix shell written from scratch in C, with my own builtins planned. Built to understand how shells work underneath: processes, file descriptors, and signals.

```
$ make run
mshell> ls -la
mshell> sort < names.txt > sorted.txt
mshell> echo done >> log.txt
mshell> cd /tmp
mshell> exit
```

## Features

- **REPL loop**: reads input with `getline`, exits cleanly on `Ctrl+D` (EOF).
- **Running programs**: `fork` + `execvp` + `waitpid`, with programs found through `PATH`.
- **Arguments**: `ls -la /home` is split into separate arguments.
- **Builtins**: `cd` (with no argument it goes to `$HOME`) and `exit`.
- **Signals**: `Ctrl+C` stops the running program, not the shell. At the prompt it clears the line and prints a new prompt.
- **Redirection**: `<` (input), `>` (overwrite output), `>>` (append output). They can be combined, for example `sort < in.txt > out.txt`.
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
2. **Split** it into words with `strtok`.
3. **Pull out redirections** (`<`, `>`, `>>`) so the program never sees them.
4. **Builtins** (`cd`, `exit`) run inside the shell process itself. `cd` can't be a separate program, because a child's working directory dies with the child.
5. **Everything else**: `fork` a child, which resets `SIGINT` to its default, sets up redirection with `open` + `dup2`, and then calls `execvp`. The shell waits for it with `waitpid`.

## Roadmap

- [ ] Pipes: `ls | grep main`
- [ ] Exit status and `$?`
- [ ] `&&`, `||`, `;`
- [ ] Quotes: `echo "hello   world"`, plus operators with no spaces like `ls>out.txt`
- [ ] Environment variables: `$HOME`, `export`, `unset`
- [ ] Custom builtins of my own
- [ ] Background jobs: `sleep 10 &`
- [ ] Job control: `Ctrl+Z`, `fg`, `bg`
- [ ] History and arrow keys
