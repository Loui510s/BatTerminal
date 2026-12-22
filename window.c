#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <raylib.h>

static char screen[65536];  // all text so far
static size_t len = 0;

static void send_key(int master, char c) {
    if (write(master, &c, 1) < 0) perror("write");
}

int main(void) {
    int master;
    pid_t pid = forkpty(&master, NULL, NULL, NULL);
    if (pid < 0) { perror("forkpty"); return 1; }

    if (pid == 0) {
        setenv("TERM", "dumb", 1);  // ask for fewer escape codes
        char *shell = getenv("SHELL");
        if (shell == NULL) shell = "/bin/sh";
        execlp(shell, shell, NULL);
        _exit(1);
    }

    InitWindow(900, 600, "My terminal");
    SetExitKey(KEY_NULL);  // Esc shouldn't close the window
    SetTargetFPS(60);

    while (!WindowShouldClose()) {
        // keyboard -> shell
        int c;
        while ((c = GetCharPressed()) > 0) send_key(master, (char)c);
        if (IsKeyPressed(KEY_ENTER)) send_key(master, '\r');
       if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE))
    send_key(master, 0x7f);
        // shell -> screen buffer (0 = don't wait)
        struct pollfd p = { .fd = master, .events = POLLIN };
        if (poll(&p, 1, 0) > 0) {
            char buf[4096];
            ssize_t n = read(master, buf, sizeof buf);
            if (n <= 0) break;
            for (ssize_t i = 0; i < n; i++) {
                if (buf[i] == '\r') continue;
		if (buf[i] == '\b') { if (len > 0) len--; continue; }
                if (len >= sizeof screen - 1) len = 0;
                screen[len++] = buf[i];
            }
           screen[len] = '\0';
        }

        BeginDrawing();
        ClearBackground(BLACK);
        DrawText(screen, 10, 10, 20, RAYWHITE);
        EndDrawing();
    }

    CloseWindow();
    return 0;
}


