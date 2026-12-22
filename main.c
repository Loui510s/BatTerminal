#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

static struct termios original;

static void restore(void) {
    tcsetattr(STDIN_FILENO, TCSANOW, &original);
}

int main(void) {
    int master;  // your end of the PTY
    pid_t pid = forkpty(&master, NULL, NULL, NULL);

    if (pid < 0) {
        perror("forkpty");
        return 1;
    }

    if (pid == 0) {
        // CHILD: becomes the shell
        char *shell = getenv("SHELL");
        if (shell == NULL) shell = "/bin/sh";
        execlp(shell, shell, NULL);
        perror("execlp");
        _exit(1);
    }

    // PARENT: raw mode, so every key is passed on immediately
    tcgetattr(STDIN_FILENO, &original);
    atexit(restore);
    struct termios raw = original;
    cfmakeraw(&raw);
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);

    struct pollfd fds[2] = {
        { .fd = STDIN_FILENO, .events = POLLIN },
        { .fd = master,       .events = POLLIN },
    };
    char buf[4096];
    ssize_t n;

    while (poll(fds, 2, -1) > 0) {
        // keyboard -> shell
        if (fds[0].revents & POLLIN) {
            n = read(STDIN_FILENO, buf, sizeof buf);
            if (n <= 0) break;
            if (write(master, buf, n) < 0) break;
        }
        // shell -> screen
        if (fds[1].revents & (POLLIN | POLLHUP)) {
            n = read(master, buf, sizeof buf);
            if (n <= 0) break;
            if (write(STDOUT_FILENO, buf, n) < 0) break;
        }
    }

    return 0;
}
