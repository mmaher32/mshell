#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>













int main(void){
    //why null?
    //Passing an array to a function in C means passing that pointer to the first ele.
    //putting null tells execvp that is the end of the array
    char *cmd1[] = {"ls",NULL};
    char *cmd2[] = {"wc", "-l", NULL};

    int fds[2];
    if(pipe(fds) < 0){
        perror("pipe");
        return 1;
    }

    pid_t pid1= fork();
    if(pid1==0){
        dup2(fds[1],STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        execvp(cmd1[0],cmd1);
        perror("ls");
        exit(1);
    }
        pid_t pid2 = fork();
    if (pid2 < 0) {
        perror("fork");
        return 1;
    }

    if (pid2 == 0) {
        dup2(fds[0], STDIN_FILENO);
        close(fds[0]);
        close(fds[1]);
        execvp(cmd2[0], cmd2);
        perror("wc");
        exit(1);
    }

    close(fds[0]);
    close(fds[1]);

    waitpid(pid1, NULL, 0);
    waitpid(pid2, NULL, 0);

    return 0;
}