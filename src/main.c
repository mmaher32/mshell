#include<stdio.h>
#include<stdlib.h>
#include <unistd.h>
#include <sys/wait.h>
#include <string.h>

#define MAX_ARGS 64



int parse_line(char *line,char **argv){
    int argc = 0;
    char *tok = strtok(line, " \t");

    while (tok!=NULL && argc<MAX_ARGS-1)
    {   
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

    while (1)
    {
        printf("mshell> ");
        fflush(stdout);
        len = getline(&line,&cap,stdin);
        if(len == -1){
            printf("\n");
            break;
        }

        if (len > 0 && line[len-1]=='\n')
            line[len-1] = '\0';

        //printf("You typed: [%s]\n", line);     

        char *argv[MAX_ARGS];
        int argc = parse_line(line, argv);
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
        if(pid==0){
            execvp(argv[0],argv);
            perror("mshell");
            exit(1);
        }
        waitpid(pid,NULL,0);
    }
    free(line);
    return 0;
}