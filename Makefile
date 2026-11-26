CC = gcc
CFLAGS = -Wall -Wextra -g

mshell: src/main.c
	$(CC) $(CFLAGS) src/main.c -o mshell

run: mshell
	./mshell 

clean:
	rm -f mshell

.PHONY: run clean