#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <raylib.h>
 
#define MAX_ROWS 300
#define MAX_COLS 500
#define HISTORY 10000  // how many old lines to remember
#define FONT_SIZE 21
 
static char cells[MAX_ROWS][MAX_COLS];
static int rows = 24, cols = 80;  // the part of the grid in use
static int row = 0, col = 0;      // the cursor
 
static char history[HISTORY][MAX_COLS];  // lines that left the top
static int saved = 0;                    // lines saved in total
static int view = 0;                     // how many lines we're scrolled back
 
// ---------- escape codes ----------
static enum { NORMAL, ESC, CSI, STRING } state = NORMAL;
static int args[8], nargs;  // the numbers in ESC[24;1H
static int private_code;    // codes like ESC[?25h, which we skip
 
static int clamp(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}
 
static void clear_cells(int r, int from, int to) {  // from..to-1
    if (to >= cols) to = MAX_COLS;  // also clear what's hidden to the right
    if (to > from) memset(&cells[r][from], ' ', to - from);
}
 
// move the rows from top and below: down if n > 0, up if n < 0
static void shift_rows(int top, int n) {
    int count = rows - top;
    int k = clamp(abs(n), 0, count);
    char *start = &cells[0][0] + top * MAX_COLS;
    if (n > 0) memmove(start + k * MAX_COLS, start, (count - k) * MAX_COLS);
    else       memmove(start, start + k * MAX_COLS, (count - k) * MAX_COLS);
    for (int i = 0; i < k; i++)
        clear_cells(n > 0 ? top + i : rows - 1 - i, 0, cols);
}
 
// ---------- scrolling back ----------
static int max_view(void) { return saved < HISTORY ? saved : HISTORY; }
 
static void scroll_view(int n) { view = clamp(view + n, 0, max_view()); }
 
// save the top row in the history, then move everything up
static void scroll_up(void) {
    memcpy(history[saved % HISTORY], cells[0], MAX_COLS);
    saved++;
    if (view > 0) scroll_view(1);  // stay at the same text while reading
    shift_rows(0, -1);
}
 
// the line to draw on row r of the window
static const char *visible_line(int r) {
    if (r >= view) return cells[r - view];
    return history[(saved - (view - r)) % HISTORY];
}
 
static void newline(void) {
    if (row < rows - 1) row++;
    else scroll_up();
}
 
// ---------- resizing ----------
static void resize_grid(int master, int new_rows, int new_cols) {
    while (row >= new_rows) { scroll_up(); row--; }  // keep the cursor visible
    for (int r = new_rows; r < rows; r++) clear_cells(r, 0, cols);
    rows = new_rows;
    cols = new_cols;
    col = clamp(col, 0, cols - 1);
    scroll_view(0);
 
    // tell the PTY, and the kernel tells the running program
    struct winsize ws = { .ws_row = rows, .ws_col = cols };
    ioctl(master, TIOCSWINSZ, &ws);
}
 
static void run_csi(char c) {
    if (private_code) return;
    int a = args[0], b = args[1];
    int n = a > 0 ? a : 1;  // a missing number usually means 1
    int x = col < cols ? col : cols - 1;
    int k = clamp(n, 0, cols - x);
 
    switch (c) {
    case 'H': case 'f':  // go to row;column (they count from 1)
        row = clamp(a - 1, 0, rows - 1);
        col = clamp(b - 1, 0, cols - 1);
        break;
    case 'A': row = clamp(row - n, 0, rows - 1); break;  // up
    case 'B': row = clamp(row + n, 0, rows - 1); break;  // down
    case 'C': col = clamp(x + n, 0, cols - 1); break;    // right
    case 'D': col = clamp(x - n, 0, cols - 1); break;    // left
    case 'G': col = clamp(n - 1, 0, cols - 1); break;    // go to column
    case 'd': row = clamp(n - 1, 0, rows - 1); break;    // go to row
    case 'K':  // clear in this row: 0 = after cursor, 1 = before, 2 = all
        clear_cells(row, a == 0 ? x : 0, a == 1 ? x + 1 : cols);
        break;
    case 'J':  // clear the screen: same numbers
        clear_cells(row, a == 0 ? x : 0, a == 1 ? x + 1 : cols);
        for (int r = 0; r < rows; r++)
            if ((r > row && a != 1) || (r < row && a != 0)) clear_cells(r, 0, cols);
        break;
    case 'L': shift_rows(row, n); break;   // insert rows
    case 'M': shift_rows(row, -n); break;  // delete rows
    case 'S': shift_rows(0, -n); break;    // scroll up
    case 'T': shift_rows(0, n); break;     // scroll down
    case '@':  // insert spaces
        memmove(&cells[row][x] + k, &cells[row][x], cols - x - k);
        clear_cells(row, x, x + k);
        break;
    case 'P':  // delete characters
        memmove(&cells[row][x], &cells[row][x] + k, cols - x - k);
        clear_cells(row, cols - k, cols);
        break;
    case 'X': clear_cells(row, x, x + k); break;  // erase characters
    }
    // everything else, like colours (m), is ignored for now
}
 
static void put_char(char c) {
    switch (state) {
    case ESC:
        if (c == '[') {
            state = CSI;
            memset(args, 0, sizeof args);
            nargs = 0;
            private_code = 0;
        } else if (c == ']' || c == 'P') state = STRING;  // e.g. window title
        else if (c == '(' || c == ')') state = ESC;       // character set
        else state = NORMAL;
        return;
    case CSI:
        if (c >= '0' && c <= '9') {
            if (args[nargs] < 10000) args[nargs] = args[nargs] * 10 + (c - '0');
        } else if (c == ';') { if (nargs < 7) nargs++; }
        else if (c >= '<' && c <= '?') private_code = 1;
        else if (c == 27) state = ESC;
        else if (c >= '@' && c <= '~') { run_csi(c); state = NORMAL; }
        return;
    case STRING:  // skip until BEL or ESC
        if (c == 7) state = NORMAL;
        else if (c == 27) state = ESC;
        return;
    case NORMAL:
        break;
    }
 
    if (c == 27) state = ESC;
    else if (c == '\n') newline();
    else if (c == '\r') col = 0;
    else if (c == '\b') { if (col > 0) col--; }
    else if (c == '\t') { col = (col / 8 + 1) * 8; if (col >= cols) col = cols - 1; }
    else if ((unsigned char)c >= 32) {
        if (col == cols) { col = 0; newline(); }
        cells[row][col++] = c;
    }
}
 
// ---------- keyboard ----------
static void send_text(int master, const char *s) {
    view = 0;  // typing jumps back to the bottom
    if (write(master, s, strlen(s)) < 0) perror("write");
}
 
static int pressed(int key) {
    return IsKeyPressed(key) || IsKeyPressedRepeat(key);
}
 
static void handle_keys(int master) {
    int c;
    while ((c = GetCharPressed()) > 0) send_text(master, (char[]){ (char)c, 0 });
    if (pressed(KEY_ENTER))     send_text(master, "\r");
    if (pressed(KEY_TAB))       send_text(master, "\t");
    if (pressed(KEY_BACKSPACE)) send_text(master, "\x7f");
    if (pressed(KEY_ESCAPE))    send_text(master, "\x1b");
    if (pressed(KEY_UP))        send_text(master, "\x1b[A");
    if (pressed(KEY_DOWN))      send_text(master, "\x1b[B");
    if (pressed(KEY_RIGHT))     send_text(master, "\x1b[C");
    if (pressed(KEY_LEFT))      send_text(master, "\x1b[D");
    if (IsKeyDown(KEY_LEFT_CONTROL))  // Ctrl+A is byte 1, Ctrl+B is 2, ...
        for (int k = KEY_A; k <= KEY_Z; k++)
            if (pressed(k)) send_text(master, (char[]){ (char)(k - KEY_A + 1), 0 });
 
    // scroll back with the mouse wheel or Shift+PageUp/PageDown
    float wheel = GetMouseWheelMove();
    if (wheel > 0) scroll_view(3);
    if (wheel < 0) scroll_view(-3);
    if (IsKeyDown(KEY_LEFT_SHIFT)) {
        if (pressed(KEY_PAGE_UP))   scroll_view(rows - 1);
        if (pressed(KEY_PAGE_DOWN)) scroll_view(-(rows - 1));
    }
}
 
int main(void) {
    memset(cells, ' ', sizeof cells);
    struct winsize ws = { .ws_row = rows, .ws_col = cols };
    int master;
    pid_t pid = forkpty(&master, NULL, NULL, &ws);
    if (pid < 0) { perror("forkpty"); return 1; }
 
    if (pid == 0) {
        setenv("TERM", "ansi", 1);  // a simple terminal with escape codes
        char *shell = getenv("SHELL");
        if (shell == NULL) shell = "/bin/sh";
        execlp(shell, shell, NULL);
        _exit(1);
    }
 
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(900, 600, "My terminal");
    SetExitKey(KEY_NULL);  // Esc shouldn't close the window
    SetTargetFPS(60);
 
    // the font must be loaded after InitWindow
    Font font = LoadFontEx("overpass-mono-light.otf", FONT_SIZE, NULL, 0);
    int cell_w = MeasureTextEx(font, "M", FONT_SIZE, 0).x;
    int cell_h = FONT_SIZE + 2;
    SetWindowSize(20 + cols * cell_w, 20 + rows * cell_h);
    SetWindowMinSize(20 + 20 * cell_w, 20 + 4 * cell_h);
 
    int running = 1;
    while (running && !WindowShouldClose()) {
        // does the window fit a different number of cells now?
        int new_rows = clamp((GetScreenHeight() - 20) / cell_h, 2, MAX_ROWS);
        int new_cols = clamp((GetScreenWidth() - 20) / cell_w, 2, MAX_COLS);
        if (new_rows != rows || new_cols != cols)
            resize_grid(master, new_rows, new_cols);
 
        handle_keys(master);
 
        // shell -> grid (0 = don't wait), up to 64 reads per frame
        struct pollfd p = { .fd = master, .events = POLLIN };
        for (int i = 0; i < 64 && poll(&p, 1, 0) > 0; i++) {
            char buf[4096];
            ssize_t n = read(master, buf, sizeof buf);
            if (n <= 0) { running = 0; break; }  // the shell has exited
            for (ssize_t j = 0; j < n; j++) put_char(buf[j]);
        }
 
        // draw the grid, then the cursor
        BeginDrawing();
        ClearBackground(BLACK);
        for (int r = 0; r < rows; r++) {
            const char *line = visible_line(r);
            for (int k = 0; k < cols; k++)
                if (line[k] != ' ')
                    DrawTextCodepoint(font, (unsigned char)line[k],
                        (Vector2){ 10 + k * cell_w, 10 + r * cell_h }, FONT_SIZE, RAYWHITE);
        }
        DrawRectangle(10 + col * cell_w, 10 + (row + view) * cell_h, 2, FONT_SIZE, GREEN);
        EndDrawing();
    }
 
    UnloadFont(font);
    CloseWindow();
    return 0;
}
 
