#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <poll.h>
#include <pty.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>
#include <raylib.h>

#define MAX_ROWS 300
#define MAX_COLS 500
#define HISTORY 10000  // how many old lines to remember
#define HISTORY_SIZE (HISTORY + MAX_ROWS)
#define FONT_SIZE 21
#ifndef FONT_PATH
#define FONT_PATH "overpass-mono-light.otf"  // the installed app sets this at build time
#endif

// ---------- your theme: { red, green, blue, 255 } ----------
static const Color theme[17] = {
    { 230, 230, 230, 255 },  // normal text
    {  40,  42,  54, 255 },  // black
    { 255,  85,  85, 255 },  // red
    {  80, 220, 120, 255 },  // green
    { 240, 200,  90, 255 },  // yellow
    {  90, 150, 255, 255 },  // blue
    { 230, 120, 200, 255 },  // magenta
    { 100, 215, 230, 255 },  // cyan
    { 210, 210, 210, 255 },  // white
    { 110, 115, 140, 255 },  // bright black (grey)
    { 255, 120, 120, 255 },  // bright red
    { 120, 245, 155, 255 },  // bright green
    { 255, 225, 130, 255 },  // bright yellow
    { 130, 180, 255, 255 },  // bright blue
    { 255, 155, 225, 255 },  // bright magenta
    { 150, 240, 250, 255 },  // bright cyan
    { 255, 255, 255, 255 },  // bright white
};
static const Color window_background = { 61, 25, 25, 255 };
static const Color cursor_color = { 80, 220, 120, 255 };
static const Color selection_color = { 125, 60, 60, 255 };

// ---------- the grid ----------
// A colour is one number:
//   0 = normal, 1-256 = colour 0-255 from the palette,
//   RGB + 0xrrggbb = an exact colour
#define RGB        0x1000000
#define TEXT_COLOR 0x2000000  // the normal text colour, used as a background
#define BACK_COLOR 0x2000001  // the window background, used as text

typedef struct {
    int ch;           // the character, as a Unicode number
    uint32_t fg, bg;  // text and background colour
} Cell;

typedef struct {
    Cell cell[MAX_COLS];
    int wrapped;  // 1 = the line was too long and continues on the next row
} Row;

static Row screens[2][MAX_ROWS];   // the normal screen, and one for vim etc.
static Row *screen = screens[0];   // the one in use
static int rows = 24, cols = 80;   // the part of the grid in use
static int row = 0, col = 0;       // the cursor (col == cols: about to wrap)
static int top = 0, bottom = 23;   // the rows that scroll

static Row *history;               // lines that left the top
static long saved = 0;             // lines saved in total
static int view = 0;               // how many lines we're scrolled back

static int selected = 0;           // is anything selected?
static long sel_from, sel_to;      // positions: line * MAX_COLS + column

// the colours we're writing in now
static uint32_t color = 0, background = 0;
static int bold = 0, reverse = 0;

// things programs can switch on and off
static int show_cursor = 1;
static int app_arrows = 0;       // arrow keys send ESC O A, not ESC [ A
static int bracketed_paste = 0;  // tell the program when we're pasting
static int line_drawing = 0;     // old way to draw lines: q means a line

typedef struct {
    int row, col, bold, reverse;
    uint32_t color, background;
} Saved;
static Saved saved_cursor[2];  // one for each screen

static int on_main(void) { return screen == screens[0]; }

static int clamp(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static void clear_cells(int r, int from, int to) {  // from..to-1
    if (to >= cols) { to = MAX_COLS; screen[r].wrapped = 0; }
    for (int i = from; i < to; i++)
        screen[r].cell[i] = (Cell){ ' ', 0, i < cols ? background : 0 };
}

// move the rows first..last down by n, or up if n < 0
static void shift_rows(int first, int last, int n) {
    int count = last - first + 1;
    int k = clamp(abs(n), 0, count);
    size_t size = (count - k) * sizeof(Row);
    if (n > 0) memmove(screen + first + k, screen + first, size);
    else       memmove(screen + first, screen + first + k, size);
    for (int i = 0; i < k; i++)
        clear_cells(n > 0 ? first + i : last - i, 0, cols);
}

// ---------- scrolling ----------
static int max_view(void) { return saved < HISTORY ? saved : HISTORY; }

static void scroll_view(int n) {
    view = on_main() ? clamp(view + n, 0, max_view()) : 0;
}

// a line by its number, counted from the very first one
static Row *get_line(long l) {
    return l >= saved ? &screen[l - saved] : &history[l % HISTORY_SIZE];
}

static void scroll_up(void) {
    if (on_main() && top == 0) {  // save the row that disappears
        history[saved % HISTORY_SIZE] = screen[0];
        saved++;
        if (view > 0) scroll_view(1);  // stay at the same text while reading
    }
    shift_rows(top, bottom, -1);
}

static void newline(void) {
    if (row == bottom) scroll_up();
    else if (row < rows - 1) row++;
}

// ---------- resizing ----------
static int row_length(const Row *r, int width) {
    if (r->wrapped) return width;
    while (width > 0 && r->cell[width - 1].ch == ' ' && r->cell[width - 1].bg == 0) width--;
    return width;
}

// Split all lines, old and visible, again so they fit the new width.
static void rewrap(int new_rows, int new_cols) {
    static Row blank;
    for (int i = 0; i < MAX_COLS; i++) blank.cell[i] = (Cell){ ' ', 0, 0 };
    Row *out = malloc(HISTORY_SIZE * sizeof(Row));
    if (out == NULL) return;

    int used = rows;  // skip the empty rows at the bottom
    while (used > row + 1 && row_length(&screen[used - 1], cols) == 0) used--;

    long n = 0;  // the line we're writing to
    int x = 0;   // and the column
    long new_top = 0, new_row = 0;
    int new_col = 0;
    out[0] = blank;

    for (long l = saved - max_view(); l < saved + used; l++) {
        const Row *line = get_line(l);
        int len = row_length(line, cols);
        int cursor = l == saved + row ? col : -1;
        if (cursor > len) len = cursor;
        if (l == saved) new_top = n;

        for (int k = 0; k <= len; k++) {
            if (k == cursor) { new_row = n; new_col = x; }
            if (k == len) break;
            if (x == new_cols) {
                out[n % HISTORY_SIZE].wrapped = 1;
                out[++n % HISTORY_SIZE] = blank;
                x = 0;
                if (k == cursor) { new_row = n; new_col = 0; }
            }
            out[n % HISTORY_SIZE].cell[x++] = line->cell[k];
        }
        if (!line->wrapped && l < saved + used - 1) {
            out[++n % HISTORY_SIZE] = blank;
            x = 0;
        }
    }
    n++;  // now the number of lines

    // which line should be at the top of the window?
    if (used == rows || n - new_top > new_rows) new_top = n > new_rows ? n - new_rows : 0;
    if (new_row < new_top) new_top = new_row;
    if (n > HISTORY_SIZE && new_top < n - HISTORY_SIZE) new_top = n - HISTORY_SIZE;

    for (int r = 0; r < MAX_ROWS; r++)
        screen[r] = r < new_rows && new_top + r < n ? out[(new_top + r) % HISTORY_SIZE] : blank;
    free(history);
    history = out;
    saved = new_top;
    row = clamp(new_row - new_top, 0, new_rows - 1);
    col = new_col;
    view = 0;
    selected = 0;
}

static void resize_grid(int master, int new_rows, int new_cols) {
    int in_app = !on_main(), app_row = row, app_col = col;
    uint32_t old_background = background;
    background = 0;
    if (in_app) {  // vim is open: also resize the screen behind it
        screen = screens[0];
        row = saved_cursor[0].row;
        col = saved_cursor[0].col;
    }
    rewrap(new_rows, new_cols);
    if (in_app) {
        saved_cursor[0].row = row;
        saved_cursor[0].col = col;
        screen = screens[1];
        row = clamp(app_row, 0, new_rows - 1);
        col = clamp(app_col, 0, new_cols - 1);
    }
    int old_rows = rows, old_cols = cols;
    rows = new_rows;
    cols = new_cols;
    if (in_app) {
        for (int r = 0; r < MAX_ROWS; r++) clear_cells(r, r < old_rows ? old_cols : 0, MAX_COLS);
        selected = 0;
    }
    background = old_background;
    top = 0;
    bottom = rows - 1;

    // tell the PTY, and the kernel tells the running program
    struct winsize ws = { .ws_row = rows, .ws_col = cols };
    ioctl(master, TIOCSWINSZ, &ws);
}

// ---------- sending text to the shell ----------
static char *outbox;  // text waiting to be sent
static size_t out_len = 0, out_size = 0;

static void send_bytes(const char *s, size_t n) {
    if (out_len + n > out_size) {
        char *bigger = realloc(outbox, (out_len + n) * 2);
        if (bigger == NULL) return;
        outbox = bigger;
        out_size = (out_len + n) * 2;
    }
    memcpy(outbox + out_len, s, n);
    out_len += n;
}

static void send_text(const char *s) { send_bytes(s, strlen(s)); }

static void flush_outbox(int master) {
    if (out_len == 0) return;
    ssize_t n = write(master, outbox, out_len);
    if (n <= 0) return;  // the shell is busy: try again next frame
    out_len -= n;
    memmove(outbox, outbox + n, out_len);
}

// ---------- escape codes ----------
#define MAX_ARGS 32
static enum { NORMAL, ESC, CHARSET, CSI, STRING } state = NORMAL;
static int args[MAX_ARGS], nargs;  // the numbers in ESC[24;1H
static char is_sub[MAX_ARGS];      // the number came after : and not ;
static char prefix;                // the ? in ESC[?25h
static int unknown;                // codes we don't know, like ESC[!p
static int last_ch = ' ';

static void save_cursor(void) {
    saved_cursor[!on_main()] = (Saved){ row, col, bold, reverse, color, background };
}

static void restore_cursor(void) {
    Saved *s = &saved_cursor[!on_main()];
    row = clamp(s->row, 0, rows - 1);
    col = clamp(s->col, 0, cols);
    bold = s->bold;
    reverse = s->reverse;
    color = s->color;
    background = s->background;
}

// vim, less and htop draw on a screen of their own
static void use_app_screen(int on) {
    if (on == !on_main()) return;
    if (on) {
        save_cursor();
        screen = screens[1];
        for (int r = 0; r < rows; r++) clear_cells(r, 0, cols);
    } else {
        screen = screens[0];
        restore_cursor();
    }
    top = 0;
    bottom = rows - 1;
    view = 0;
    selected = 0;
}

static void set_mode(int mode, int on) {  // ESC[?25h turns on, l turns off
    switch (mode) {
    case 1: app_arrows = on; break;
    case 25: show_cursor = on; break;
    case 47: case 1047: case 1049: use_app_screen(on); break;
    case 2004: bracketed_paste = on; break;
    }
}

// 38;5;n is colour n, and 38;2;r;g;b is an exact colour
static int long_color(int i, uint32_t *result) {
    int subs = 0;  // the same with : between the numbers
    while (i + subs + 1 <= nargs && is_sub[i + subs + 1]) subs++;
    int left = subs > 0 ? subs : nargs - i;
    if (left >= 2 && args[i + 1] == 5) {
        *result = clamp(args[i + 2], 0, 255) + 1;
        return subs > 0 ? subs : 2;
    }
    if (left >= 4 && args[i + 1] == 2) {
        int *c = &args[i + (subs >= 5 ? 3 : 2)];
        *result = RGB | clamp(c[0], 0, 255) << 16 | clamp(c[1], 0, 255) << 8 | clamp(c[2], 0, 255);
        return subs > 0 ? subs : 4;
    }
    return subs;
}

static void set_colors(void) {
    for (int i = 0; i <= nargs; i++) {
        int a = args[i];
        if (is_sub[i]) continue;
        if (a == 0) color = background = bold = reverse = 0;
        else if (a == 1) bold = 1;
        else if (a == 7) reverse = 1;
        else if (a == 22) bold = 0;
        else if (a == 27) reverse = 0;
        else if (a >= 30 && a <= 37) color = a - 29;
        else if (a == 38) i += long_color(i, &color);
        else if (a == 39) color = 0;
        else if (a >= 40 && a <= 47) background = a - 39;
        else if (a == 48) i += long_color(i, &background);
        else if (a == 49) background = 0;
        else if (a >= 90 && a <= 97) color = a - 81;
        else if (a >= 100 && a <= 107) background = a - 91;
    }
}

static void put_cell(int ch);

static void run_csi(char c) {
    if (unknown) return;
    if (prefix == '?' && (c == 'h' || c == 'l'))
        for (int i = 0; i <= nargs; i++) set_mode(args[i], c == 'h');
    if (prefix) return;

    int a = args[0], b = args[1];
    int n = a > 0 ? a : 1;  // a missing number usually means 1
    int x = col < cols ? col : cols - 1;
    int k = clamp(n, 0, cols - x);
    Cell *here = &screen[row].cell[x];

    switch (c) {
    case 'H': case 'f':  // go to row;column (they count from 1)
        row = clamp(a - 1, 0, rows - 1);
        col = clamp(b - 1, 0, cols - 1);
        break;
    case 'A': row = clamp(row - n, row >= top ? top : 0, rows - 1); break;           // up
    case 'B': row = clamp(row + n, 0, row <= bottom ? bottom : rows - 1); break;     // down
    case 'C': col = clamp(x + n, 0, cols - 1); break;          // right
    case 'D': col = clamp(x - n, 0, cols - 1); break;          // left
    case 'E': row = clamp(row + n, 0, rows - 1); col = 0; break;
    case 'F': row = clamp(row - n, 0, rows - 1); col = 0; break;
    case 'G': case '`': col = clamp(n - 1, 0, cols - 1); break;  // go to column
    case 'd': row = clamp(n - 1, 0, rows - 1); break;            // go to row
    case 'Z': col = clamp(((x + 7) / 8 - n) * 8, 0, cols - 1); break;  // tab back
    case 'K':  // clear in this row: 0 = after cursor, 1 = before, 2 = all
        clear_cells(row, a == 0 ? x : 0, a == 1 ? x + 1 : cols);
        break;
    case 'J':  // clear the screen: same numbers, and 3 = the history
        if (a == 3) { saved = 0; view = 0; selected = 0; break; }
        clear_cells(row, a == 0 ? x : 0, a == 1 ? x + 1 : cols);
        for (int r = 0; r < rows; r++)
            if ((r > row && a != 1) || (r < row && a != 0)) clear_cells(r, 0, cols);
        break;
    case 'L': if (row >= top && row <= bottom) { shift_rows(row, bottom, n); col = 0; } break;
    case 'M': if (row >= top && row <= bottom) { shift_rows(row, bottom, -n); col = 0; } break;
    case 'S': for (int i = 0; i < n && i < rows; i++) scroll_up(); break;
    case 'T': shift_rows(top, bottom, n); break;
    case 'r':  // only scroll the rows from a to b
        top = clamp(a - 1, 0, rows - 1);
        bottom = b > 0 ? clamp(b - 1, 0, rows - 1) : rows - 1;
        if (top >= bottom) { top = 0; bottom = rows - 1; }
        row = col = 0;
        break;
    case '@':  // insert spaces
        memmove(here + k, here, (cols - x - k) * sizeof(Cell));
        clear_cells(row, x, x + k);
        break;
    case 'P':  // delete characters
        memmove(here, here + k, (cols - x - k) * sizeof(Cell));
        clear_cells(row, cols - k, cols);
        break;
    case 'X': clear_cells(row, x, x + k); break;  // erase characters
    case 'b':  // repeat the last character
        for (int i = 0; i < n && i < rows * cols; i++) put_cell(last_ch);
        break;
    case 's': save_cursor(); break;
    case 'u': restore_cursor(); break;
    case 'm': set_colors(); break;
    case 'c': send_text("\x1b[?1;2c"); break;  // "which terminal are you?"
    case 'n': {                                // "where is the cursor?"
        char reply[32];
        snprintf(reply, sizeof reply, "\x1b[%d;%dR", row + 1, x + 1);
        send_text(a == 6 ? reply : "\x1b[0n");
        break;
    }
    }
    // everything else is ignored
}

static void run_esc(char c) {  // codes without a [
    switch (c) {
    case '7': save_cursor(); break;
    case '8': restore_cursor(); break;
    case 'D': newline(); break;
    case 'E': newline(); col = 0; break;
    case 'M':  // up, and scroll down at the top
        if (row == top) shift_rows(top, bottom, 1);
        else if (row > 0) row--;
        break;
    case 'c':  // reset
        use_app_screen(0);
        color = background = bold = reverse = line_drawing = 0;
        app_arrows = bracketed_paste = 0;
        show_cursor = 1;
        top = row = col = 0;
        bottom = rows - 1;
        for (int r = 0; r < rows; r++) clear_cells(r, 0, cols);
        break;
    }
}

// a character in the current colours
static Cell make_cell(int ch) {
    uint32_t fg = color, bg = background;
    if (bold && fg >= 1 && fg <= 8) fg += 8;  // bold uses the bright colours
    if (reverse) {
        uint32_t old_fg = color;
        fg = bg ? bg : BACK_COLOR;
        bg = old_fg ? old_fg : TEXT_COLOR;
    }
    return (Cell){ ch, fg, bg };
}

static void put_cell(int ch) {
    int width = ch < 127 ? 1 : wcwidth(ch);
    if (width == 0) return;    // accents that belong to the letter before
    if (width < 0) width = 1;
    if (col + width > cols) {  // no room: continue on the next row
        screen[row].wrapped = 1;
        col = 0;
        newline();
    }
    screen[row].cell[col++] = make_cell(ch);
    if (width == 2 && col < cols) screen[row].cell[col++] = make_cell(' ');
    last_ch = ch;
}

static void put_control(char c) {  // characters that do something
    if (c == 27) state = ESC;
    else if (c == '\n' || c == '\v' || c == '\f') newline();
    else if (c == '\r') col = 0;
    else if (c == '\b') { if (col > 0) col--; }
    else if (c == '\t') col = clamp((col / 8 + 1) * 8, 0, cols - 1);
}

static void put_char(char c) {
    static int ch = 0, more = 0;  // the character so far, and bytes left

    switch (state) {
    case ESC:
        state = NORMAL;
        if (c == '[') {
            state = CSI;
            memset(args, 0, sizeof args);
            memset(is_sub, 0, sizeof is_sub);
            nargs = prefix = unknown = 0;
        } else if (c == ']' || c == 'P' || c == '_' || c == '^' || c == 'X') state = STRING;
        else if (c == '(' || c == ')' || c == '#' || c == ' ' || c == '%') { state = CHARSET; prefix = c; }
        else run_esc(c);
        return;
    case CHARSET:
        if (prefix == '(') line_drawing = c == '0';
        state = NORMAL;
        return;
    case CSI:
        if (c >= '0' && c <= '9') {
            if (args[nargs] < 10000) args[nargs] = args[nargs] * 10 + (c - '0');
        } else if (c == ';' || c == ':') {
            if (nargs < MAX_ARGS - 1) is_sub[++nargs] = c == ':';
            else unknown = 1;
        } else if (c >= '<' && c <= '?') prefix = c;
        else if (c >= ' ' && c <= '/') unknown = 1;
        else if (c >= '@' && c <= '~') { state = NORMAL; run_csi(c); }
        else if (c >= 0) put_control(c);
        return;
    case STRING:  // e.g. the window title: skip until BEL or ESC
        if (c == 7) state = NORMAL;
        else if (c == 27) state = ESC;
        return;
    case NORMAL:
        break;
    }

    // UTF-8: the first byte says how many bytes the character has
    unsigned char u = c;
    if (more > 0 && (u & 0xC0) == 0x80) {
        ch = ch << 6 | (u & 0x3F);
        if (--more == 0) put_cell(ch >= 0xA0 && ch <= 0x10FFFF ? ch : 0xFFFD);
        return;
    }
    if (more > 0) { more = 0; put_cell(0xFFFD); }  // it was cut off
    if (u < 32) put_control(c);
    else if (u < 127) {
        static const char letters[] = "xqlkmjtuwvn";
        static const wchar_t lines[] = L"│─┌┐└┘├┤┴┬┼";  // for the old line drawing
        const char *found = line_drawing ? strchr(letters, c) : NULL;
        put_cell(found ? lines[found - letters] : c);
    }
    else if (u >= 0xF0 && u < 0xF8) { ch = u & 0x07; more = 3; }
    else if (u >= 0xE0 && u < 0xF0) { ch = u & 0x0F; more = 2; }
    else if (u >= 0xC0 && u < 0xE0) { ch = u & 0x1F; more = 1; }
    else if (u != 127) put_cell(0xFFFD);
}

// ---------- keyboard ----------
static int pressed(int key) {
    return IsKeyPressed(key) || IsKeyPressedRepeat(key);
}

static void send_char(int ch) {
    int size;
    const char *s = CodepointToUTF8(ch, &size);
    send_bytes(s, size);
}

static void arrow(char c) {
    send_bytes((char[]){ 27, app_arrows ? 'O' : '[', c }, 3);
}

static void paste(void) {
    const char *text = GetClipboardText();
    if (text == NULL) return;
    // with these around it, the shell waits for you to press Enter
    if (bracketed_paste) send_text("\x1b[200~");
    for (; *text; text++) {
        if (*text == '\n') send_text("\r");
        else if (*text == '\t' || (unsigned char)*text >= 32) send_bytes(text, 1);
    }
    if (bracketed_paste) send_text("\x1b[201~");
}

static void handle_keys(void) {
    size_t before = out_len;
    int ch;
    while ((ch = GetCharPressed()) > 0) send_char(ch);
    if (pressed(KEY_ENTER))     send_text("\r");
    if (pressed(KEY_KP_ENTER))  send_text("\r");
    if (pressed(KEY_TAB))       send_text("\t");
    if (pressed(KEY_BACKSPACE)) send_text("\x7f");
    if (pressed(KEY_ESCAPE))    send_text("\x1b");
    if (pressed(KEY_DELETE))    send_text("\x1b[3~");
    if (pressed(KEY_UP))        arrow('A');
    if (pressed(KEY_DOWN))      arrow('B');
    if (pressed(KEY_RIGHT))     arrow('C');
    if (pressed(KEY_LEFT))      arrow('D');
    if (pressed(KEY_HOME))      arrow('H');
    if (pressed(KEY_END))       arrow('F');

    int ctrl = IsKeyDown(KEY_LEFT_CONTROL), shift = IsKeyDown(KEY_LEFT_SHIFT);
    if (ctrl && !shift) {  // Ctrl+A is byte 1, Ctrl+B is 2, ...
        for (int k = KEY_A; k <= KEY_Z; k++)
            if (pressed(k)) send_bytes((char[]){ (char)(k - KEY_A + 1) }, 1);
    }

    // paste with Ctrl+Shift+V (copying is in handle_mouse)
    if (ctrl && shift && IsKeyPressed(KEY_V)) paste();

    if (!shift && pressed(KEY_PAGE_UP))   send_text("\x1b[5~");
    if (!shift && pressed(KEY_PAGE_DOWN)) send_text("\x1b[6~");
    if (out_len > before) view = 0;  // typing jumps back to the bottom

    // scroll back with the mouse wheel or Shift+PageUp/PageDown
    if (shift && pressed(KEY_PAGE_UP))   scroll_view(rows - 1);
    if (shift && pressed(KEY_PAGE_DOWN)) scroll_view(-(rows - 1));
    float wheel = GetMouseWheelMove();
    if (wheel != 0 && on_main()) scroll_view(wheel > 0 ? 3 : -3);
    else if (wheel != 0)  // in vim and less: move the cursor
        for (int i = 0; i < 3; i++) arrow(wheel > 0 ? 'A' : 'B');
}

// ---------- selecting text ----------
static int is_selected(long pos) {
    if (!selected) return 0;
    return sel_from <= sel_to ? pos >= sel_from && pos <= sel_to
                              : pos >= sel_to && pos <= sel_from;
}

static void copy_selection(void) {
    long a = sel_from < sel_to ? sel_from : sel_to;
    long b = sel_from < sel_to ? sel_to : sel_from;
    long first = a / MAX_COLS, last = b / MAX_COLS;
    char *text = malloc((last - first + 1) * (MAX_COLS * 4 + 1) + 1);
    if (text == NULL) return;
    size_t len = 0;

    for (long l = first; l <= last; l++) {
        const Row *line = get_line(l);
        int start = l == first ? a % MAX_COLS : 0;
        int end = l == last ? b % MAX_COLS : cols - 1;
        if (!line->wrapped)  // skip empty space
            while (end >= start && line->cell[end].ch == ' ') end--;
        for (int k = start; k <= end; k++) {
            int size;
            const char *s = CodepointToUTF8(line->cell[k].ch, &size);
            memcpy(text + len, s, size);
            len += size;
        }
        if (l < last && !line->wrapped) text[len++] = '\n';
    }
    text[len] = '\0';
    SetClipboardText(text);
    free(text);
}

static void handle_mouse(int cell_w, int cell_h) {
    Vector2 mouse = GetMousePosition();
    int r = clamp((mouse.y - 10) / cell_h, 0, rows - 1);
    int k = clamp((mouse.x - 10) / cell_w, 0, cols - 1);
    long pos = (saved - view + r) * MAX_COLS + k;

    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        selected = 0;
        sel_from = pos;
    } else if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) && (selected || pos != sel_from)) {
        selected = 1;
        sel_to = pos;
    }

    if (selected && IsKeyDown(KEY_LEFT_CONTROL) && IsKeyDown(KEY_LEFT_SHIFT)
        && IsKeyPressed(KEY_C)) copy_selection();
}

// ---------- drawing ----------
static Color get_color(uint32_t c) {
    if (c == 0 || c == TEXT_COLOR) return theme[0];
    if (c == BACK_COLOR) return window_background;
    if (c & RGB) return (Color){ c >> 16 & 255, c >> 8 & 255, c & 255, 255 };
    if (c <= 16) return theme[c];
    c -= 17;
    if (c < 216) {  // a cube of 6 x 6 x 6 colours
        int r = c / 36, g = c / 6 % 6, b = c % 6;
        return (Color){ r ? 55 + r * 40 : 0, g ? 55 + g * 40 : 0, b ? 55 + b * 40 : 0, 255 };
    }
    int grey = 8 + (c - 216) * 10;  // then 24 greys
    return (Color){ grey, grey, grey, 255 };
}

// Which way the lines go in U+2500 to U+257F, one digit for each character:
// 1 = left, 2 = right, 4 = up, 8 = down, added together.
static const char *box_lines =
    "33cc33cc33ccaaaa999966665555eeee"
    "eeeeddddddddbbbbbbbb77777777ffff"
    "ffffffffffff33cc3caaa999666555ee"
    "edddbbb777fffa956000142814283c3c";

// Lines and blocks are drawn by hand, so they join up between the cells.
static int draw_shape(int ch, int x, int y, int w, int h, Color color) {
    if (ch >= 0x2500 && ch <= 0x257F) {
        char d = box_lines[ch - 0x2500];
        int arms = d >= 'a' ? d - 'a' + 10 : d - '0';
        int mx = x + w / 2, my = y + h / 2;
        if (arms == 0) return 0;
        if (arms & 1) DrawRectangle(x, my, w / 2 + 1, 1, color);
        if (arms & 2) DrawRectangle(mx, my, x + w - mx, 1, color);
        if (arms & 4) DrawRectangle(mx, y, 1, h / 2 + 1, color);
        if (arms & 8) DrawRectangle(mx, my, 1, y + h - my, color);
        return 1;
    }
    if (ch >= 0x2580 && ch <= 0x259F) {
        int n = ch - 0x2580;
        if (n == 0) DrawRectangle(x, y, w, h / 2, color);
        else if (n <= 8) { int t = h * n / 8; DrawRectangle(x, y + h - t, w, t, color); }
        else if (n <= 15) DrawRectangle(x, y, w * (16 - n) / 8, h, color);
        else if (n == 16) DrawRectangle(x + w / 2, y, w - w / 2, h, color);
        else if (n <= 19) DrawRectangle(x, y, w, h, Fade(color, (n - 16) * 0.25f));
        else if (n == 20) DrawRectangle(x, y, w, h / 8, color);
        else if (n == 21) DrawRectangle(x + w - w / 8, y, w / 8, h, color);
        else {  // quarters: 1 = top left, 2 = top right, 4 and 8 = below
            static const char quarters[] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 };
            int q = quarters[n - 22];
            if (q & 1) DrawRectangle(x, y, w / 2, h / 2, color);
            if (q & 2) DrawRectangle(x + w / 2, y, w - w / 2, h / 2, color);
            if (q & 4) DrawRectangle(x, y + h / 2, w / 2, h - h / 2, color);
            if (q & 8) DrawRectangle(x + w / 2, y + h / 2, w - w / 2, h - h / 2, color);
        }
        return 1;
    }
    if (ch >= 0x2800 && ch <= 0x28FF) {  // braille dots, used for graphs in btop
        static const char dot_x[] = { 0, 0, 0, 1, 1, 1, 0, 1 }, dot_y[] = { 0, 1, 2, 0, 1, 2, 3, 3 };
        for (int i = 0; i < 8; i++)
            if ((ch - 0x2800) >> i & 1)
                DrawRectangle(x + w / 4 + dot_x[i] * w / 2 - 1, y + h / 8 + dot_y[i] * h / 4 - 1, 2, 2, color);
        return 1;
    }
    return 0;
}

static void draw(Font font, int cell_w, int cell_h) {
    BeginDrawing();
    ClearBackground(window_background);
    for (int r = 0; r < rows; r++) {
        long l = saved - view + r;
        const Cell *line = get_line(l)->cell;
        int y = 10 + r * cell_h;
        // all backgrounds first, so they never cover a letter
        for (int k = 0; k < cols; k++) {
            if (line[k].bg != 0)
                DrawRectangle(10 + k * cell_w, y, cell_w, cell_h, get_color(line[k].bg));
            if (is_selected(l * MAX_COLS + k))
                DrawRectangle(10 + k * cell_w, y, cell_w, cell_h, selection_color);
        }
        for (int k = 0; k < cols; k++) {
            int x = 10 + k * cell_w;
            Color c = get_color(line[k].fg);
            if (line[k].ch != ' ' && !draw_shape(line[k].ch, x, y, cell_w, cell_h, c))
                DrawTextCodepoint(font, line[k].ch, (Vector2){ x, y }, FONT_SIZE, c);
        }
    }
    if (show_cursor && row + view < rows)
        DrawRectangle(10 + clamp(col, 0, cols - 1) * cell_w, 10 + (row + view) * cell_h,
                      2, FONT_SIZE, cursor_color);
    EndDrawing();
}

// load the characters we need: plain letters, æøå and friends, and symbols
static Font load_font(void) {
    static const int ranges[][2] = {
        { 0x20, 0x7E }, { 0xA0, 0x17F }, { 0x2D8, 0x2DD }, { 0x2010, 0x2026 },
        { 0x2074, 0x208E }, { 0x20A9, 0x20AC }, { 0x2122, 0x2122 },
        { 0x2190, 0x2199 }, { 0x2200, 0x22FF }, { 0x2571, 0x2573 },
    };
    int list[1024], n = 0;
    for (size_t i = 0; i < sizeof ranges / sizeof ranges[0]; i++)
        for (int ch = ranges[i][0]; ch <= ranges[i][1]; ch++) list[n++] = ch;
   return LoadFontEx(FONT_PATH, FONT_SIZE, list, n);}

int main(void) {
    setlocale(LC_CTYPE, "C.UTF-8");  // for wcwidth()
    history = malloc(HISTORY_SIZE * sizeof(Row));
    if (history == NULL) { perror("malloc"); return 1; }
    for (int s = 0; s < 2; s++) {
        screen = screens[s];
        for (int r = 0; r < MAX_ROWS; r++) clear_cells(r, 0, MAX_COLS);
    }
    screen = screens[0];

    struct winsize ws = { .ws_row = rows, .ws_col = cols };
    int master;
    pid_t pid = forkpty(&master, NULL, NULL, &ws);
    if (pid < 0) { perror("forkpty"); return 1; }

    if (pid == 0) {
        setenv("TERM", "xterm-256color", 1);  // the codes we understand
        setenv("COLORTERM", "truecolor", 1);
        char *shell = getenv("SHELL");
        if (shell == NULL) shell = "/bin/sh";
        execlp(shell, shell, NULL);
        _exit(1);
    }
    fcntl(master, F_SETFL, O_NONBLOCK);  // never wait for a busy shell
    struct termios tty;
    if (tcgetattr(master, &tty) == 0) {  // Backspace removes a whole æ
        tty.c_iflag |= IUTF8;
        tcsetattr(master, TCSANOW, &tty);
    }

    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(900, 600, "BatTerminal");
    SetExitKey(KEY_NULL);  // Esc shouldn't close the window
    SetTargetFPS(60);

    // the font must be loaded after InitWindow
    Font font = load_font();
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

        handle_keys();
        handle_mouse(cell_w, cell_h);
        flush_outbox(master);

        // shell -> grid (0 = don't wait), up to 64 reads per frame
        struct pollfd p = { .fd = master, .events = POLLIN };
        for (int i = 0; i < 64 && poll(&p, 1, 0) > 0; i++) {
            char buf[4096];
            ssize_t n = read(master, buf, sizeof buf);
            if (n < 0 && errno == EAGAIN) break;
            if (n <= 0) { running = 0; break; }  // the shell has exited
            for (ssize_t j = 0; j < n; j++) put_char(buf[j]);
            flush_outbox(master);
        }

        draw(font, cell_w, cell_h);
    }

    UnloadFont(font);
    CloseWindow();
    return 0;
}
