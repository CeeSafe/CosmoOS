/*
 * test_conterm.c - The console as a terminal: the framebuffer's screen
 * (kernel/core/fbscreen.cee) and the keyboards' keys (kernel/tty/contty.cee).
 *
 * The screen is held to two things. What a program's sequences leave on it, as
 * the Linux console would, a screen at a time. And that the pixels say what the
 * text does: every cell drawn is kept here, and after every write, any write at
 * all, each cell shows its character and colours, but for the cursor's, which
 * shows them exchanged.
 *
 * The keys are held to the terminfo description of `linux`, which is what the
 * console's programs believe, and their repeat to a clock the test moves.
 */

#include "harness.h"

#include <kernel/console.h>
#include <kernel/fbcon.h>
#include <kernel/font.h>
#include <kernel/timer.h>
#include <kernel/tty.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the kernel's side ---- */

static struct tty g_tty = { .flags = TTY_DEFAULT_MODES, .name = "console" };
struct tty *tty_console(void) { return &g_tty; }

static char g_in[4096];
static size_t g_in_n;
void tty_input(struct tty *t, const uint8_t *b, size_t n)
{
    EXPECT(t == &g_tty && harness_locks_held() == 0 && g_in_n + n < sizeof(g_in));
    memcpy(g_in + g_in_n, b, n);
    g_in_n += n;
}
static char g_out[4096];
static size_t g_out_n;
static unsigned g_out_calls;
void console_write(const char *s, size_t n)
{
    EXPECT(g_out_n + n <= sizeof(g_out));
    memcpy(g_out + g_out_n, s, n);
    g_out_n += n;
    g_out_calls++;
}

static uint64_t g_now = 1000;
static struct timer *g_timer;     /* the one timer, when it is pending */
static uint64_t g_due;
static bool g_taken;               /* a program has /dev/input open */
bool input_taken(void) { return g_taken; }
uint64_t clock_now_ns(void) { return g_now; }
void timer_setup(struct timer *t, timer_fn fn, void *arg) { t->fn = fn; t->arg = arg; }
void timer_start(struct timer *t, uint64_t delay)
{
    EXPECT(g_timer == NULL && t->fn != NULL);
    g_timer = t;
    g_due = g_now + delay;
}
bool timer_cancel(struct timer *t)
{
    bool was = g_timer == t;
    g_timer = NULL;
    return was;
}
static void pass(uint64_t ms)
{
    uint64_t until = g_now + ms * 1000000;
    while (g_timer != NULL && g_due <= until) {
        struct timer *t = g_timer;
        g_now = g_due;
        g_timer = NULL;
        t->fn(t, t->arg);
    }
    g_now = until;
}

/* ---- the screen ---- */

#define COLS_MAX 40
#define ROWS_MAX 12
static struct fbcon_screen g_s;
static char g_text[COLS_MAX * ROWS_MAX * 2];
static struct { uint8_t ch, attr; } g_shown[COLS_MAX * ROWS_MAX];
static unsigned g_drawn;

void fbcon_draw_cell(void *ctx, uint32_t col, uint32_t row, uint32_t ch, uint32_t attr)
{
    EXPECT(ctx == &g_s && col < g_s.cols && row < g_s.rows && ch < 256 && attr < 256);
    g_shown[row * g_s.cols + col].ch = (uint8_t)ch;
    g_shown[row * g_s.cols + col].attr = (uint8_t)attr;
    g_drawn++;
}

static void start(uint32_t cols, uint32_t rows)
{
    memset(&g_s, 0xa5, sizeof(g_s));
    g_s.text = g_text;
    g_s.cols = cols;
    g_s.rows = rows;
    g_s.ctx = &g_s;
    fbcon_screen_start(&g_s);
    for (unsigned i = 0; i < cols * rows; i++) {
        g_shown[i].ch = ' ';
        g_shown[i].attr = 0x07;
    }
}

/* The pixels against the text, and the state in its bounds. */
static bool in_step(void)
{
    unsigned n = g_s.cols * g_s.rows, wrong = 0, at = n;
    if (!(g_s.flags & 16))   /* the cursor is not hidden */
        at = g_s.cy * g_s.cols + (g_s.cx < g_s.cols ? g_s.cx : g_s.cols - 1);
    for (unsigned i = 0; i < n; i++) {
        uint8_t ch = (uint8_t)g_text[i], attr = (uint8_t)g_text[n + i];
        if (i == at)
            attr = (uint8_t)(attr >> 4 | attr << 4);
        wrong += g_shown[i].ch != ch || g_shown[i].attr != attr;
    }
    return wrong == 0 && g_s.cx <= g_s.cols && g_s.cy < g_s.rows && g_s.top < g_s.bottom && g_s.bottom <= g_s.rows;
}

static void out(const char *s) { fbcon_screen_write(&g_s, s, strlen(s)); }

/* The rows, joined with `|`, each without its trailing blanks, the last ones empty left out. */
static const char *screen(void)
{
    static char buf[COLS_MAX * ROWS_MAX + ROWS_MAX + 1];
    size_t n = 0, last = 0;
    for (unsigned y = 0; y < g_s.rows; y++) {
        size_t begin = n;
        for (unsigned x = 0; x < g_s.cols; x++) {
            char c = g_text[y * g_s.cols + x];
            buf[n++] = c;
            if (c != ' ')
                begin = n;
        }
        n = begin;
        if (n > 0 && (n == 0 || buf[n - 1] != '|'))
            last = n;
        buf[n++] = '|';
    }
    buf[last] = '\0';
    return buf;
}

static bool shows(const char *written, const char *want, uint32_t x, uint32_t y)
{
    start(10, 5);
    out(written);
    const char *got = screen();
    bool good = strcmp(got, want) == 0 && g_s.cx == x && g_s.cy == y && in_step();
    if (!good) {
        printf("  wrote ");
        for (const char *p = written; *p; p++)
            printf(*p < 32 ? "\\%03o" : "%c", *p);
        printf("\n  wanted \"%s\" at %u,%u\n  got    \"%s\" at %u,%u\n", want, x, y, got, g_s.cx, g_s.cy);
    }
    return good;
}
static uint8_t attr_at(unsigned x, unsigned y) { return (uint8_t)g_text[g_s.cols * g_s.rows + y * g_s.cols + x]; }

static void test_erase(void)
{
#define FULL_ROWS "aaaa|bbbb|cccc|dddd|eeee"
#define FULL "aaaa\nbbbb\ncccc\ndddd\neeee"
    EXPECT(shows(FULL "\033[H\033[J", "", 0, 0));                       /* what `clear` writes */
    EXPECT(shows(FULL "\033[2J", "", 4, 4));                            /* the cursor stays */
    EXPECT(shows(FULL "\033[3;3H\033[J", "aaaa|bbbb|cc", 2, 2));
    EXPECT(shows(FULL "\033[3;3H\033[0J", "aaaa|bbbb|cc", 2, 2));
    EXPECT(shows(FULL "\033[3;3H\033[1J", "||   c|dddd|eeee", 2, 2));
    EXPECT(shows(FULL "\033[3;3H\033[7J", FULL_ROWS, 2, 2));
    EXPECT(shows(FULL "\033[2;3H\033[K", "aaaa|bb|cccc|dddd|eeee", 2, 1));
    EXPECT(shows(FULL "\033[2;3H\033[1K", "aaaa|   b|cccc|dddd|eeee", 2, 1));
    EXPECT(shows(FULL "\033[2;3H\033[2K", "aaaa||cccc|dddd|eeee", 2, 1));
    EXPECT(shows("0123456789\033[Kab", "012345678a|b", 1, 1));          /* a wrap that waited is off */
    EXPECT(shows("abcdef\033[1;3H\033[2X", "ab  ef", 2, 0));
    EXPECT(shows("abcdef\033[1;3H\033[99X", "ab", 2, 0));
    EXPECT(shows(FULL "\033c", "", 0, 0));
    /* An erased cell takes the background, and not reverse video's. */
    EXPECT(shows("\033[44;7mx\033[K", "x", 1, 0) && attr_at(0, 0) == 0x74 && attr_at(5, 0) == 0x47);
}

static void test_moves(void)
{
    EXPECT(shows("\033[2;4Hx", "|   x", 4, 1));
    EXPECT(shows("\033[2;4fx", "|   x", 4, 1));
    EXPECT(shows("\033[;4Hx", "   x", 4, 0));
    EXPECT(shows("\033[3Hx", "||x", 1, 2));
    EXPECT(shows("\033[99;99Hx", "||||         x", 10, 4));
    EXPECT(shows("\033[3;3H\033[A\033[Cx", "|   x", 4, 1));
    EXPECT(shows("\033[3;3H\033[99A\033[99Dx", "x", 1, 0));
    EXPECT(shows("\033[3;3H\033[99B\033[99Cx", "||||         x", 10, 4));
    EXPECT(shows("\033[3;3H\033[Ex", "|||x", 1, 3));
    EXPECT(shows("\033[3;3H\033[2Fx", "x", 1, 0));
    EXPECT(shows("\033[3;3H\033[7Gx\033[2`y", "|| y    x", 2, 2));
    EXPECT(shows("\033[3;3H\033[dx\033[5dy", "  x||||   y", 4, 4));
    EXPECT(shows("a\tb\r\tc", "a       c", 9, 0));
    EXPECT(shows("abcdefghij\r\tX\t", "abcdefghXj", 9, 0));             /* a tab moves over text, and stops at the edge */
    EXPECT(shows("\033[1;10H\033[Zx\033[2Zy", "y       x", 1, 0));
    EXPECT(shows("ab\b\bc", "cb", 1, 0));
    EXPECT(shows("ab\vc\nd", "ab|  c|d", 1, 2));                        /* a line feed alone, and a new line */
    EXPECT(shows("ab\033Dc\033Ed", "ab|  c|d", 1, 2));
    EXPECT(shows("ab\0337\033[31m\033[3;3Hc\0338d", "abd||  c", 3, 0) && attr_at(2, 0) == 0x07 && attr_at(2, 2) == 0x01);
    EXPECT(shows("ab\033[s\033[3;3Hc\033[ud", "abd||  c", 3, 0));
}

static void test_lines(void)
{
    /* The terminal reads lines: a scroll goes a quarter of the screen (of five rows: one). */
    EXPECT(shows("a\nb\nc\nd\ne\nf", "b|c|d|e|f", 1, 4));
    EXPECT(shows("0123456789ab", "0123456789|ab", 2, 1));
    EXPECT(shows("\033[?7l0123456789ab", "012345678b", 10, 0));
    EXPECT(shows("\033[?7l0123\033[?7h456789ab", "0123456789|ab", 2, 1));
    EXPECT(shows("a\nb\nc\nd\ne\033[H\033Mx", "x|a|b|c|d", 1, 0));
    /* A wrap that waits is off when the cursor goes to another row by itself. */
    EXPECT(shows("0123456789\vx", "0123456789|         x", 10, 1));
    EXPECT(shows("0123456789\033Dx", "0123456789|         x", 10, 1));
    EXPECT(shows("a\n0123456789\033Mx", "a        x|0123456789", 10, 0));
    /* A region: its bottom scrolls it alone, below it nothing scrolls. */
    EXPECT(shows("a\nb\nc\nd\ne\033[2;4rx", "x|b|c|d|e", 1, 0));
    EXPECT(shows("a\nb\nc\nd\ne\033[2;4r\033[4;1H\nx", "a|c|d|x|e", 1, 3));
    EXPECT(shows("a\nb\nc\nd\ne\033[2;4r\033[2;1H\033Mx", "a|x|b|c|e", 1, 1));
    EXPECT(shows("a\nb\nc\nd\ne\033[2;4r\033[5;1H\n\nx", "a|b|c|d|x", 1, 4));
    EXPECT(shows("a\nb\nc\nd\ne\033[2;4r\033[3;1H\033[99Ax\033[99By", "a|x|c|dy|e", 2, 3));
    EXPECT(shows("a\nb\nc\nd\ne\033[2;4r\033[r\033[5;1H\nx", "b|c|d|e|x", 1, 4));
    EXPECT(shows("a\nb\nc\nd\ne\033[4;4r\nx", "b|c|d|e|x", 1, 4));     /* one row is no region */
    EXPECT(shows("a\nb\nc\nd\ne\033[2;1H\033[2L", "a|||b|c", 0, 1));
    EXPECT(shows("a\nb\nc\nd\ne\033[2;3H\033[2M", "a|d|e", 2, 1));   /* the column stays */
    EXPECT(shows("a\nb\nc\nd\ne\033[2;6r\nx", "b|c|d|e|x", 1, 4));     /* and nor is one past the screen */
    EXPECT(shows("a\nb\nc\nd\ne\033[2;4r\033[3;1H\033[9L", "a|b|||e", 0, 2));
    EXPECT(shows("a\nb\nc\nd\ne\033[2;4r\033[5;1H\033[L\033[M", "a|b|c|d|e", 0, 4));
    EXPECT(shows("a\nb\nc\nd\ne\033[2S", "c|d|e", 1, 4));
    EXPECT(shows("a\nb\nc\nd\ne\033[2T", "||a|b|c", 1, 4));
    /* Characters. */
    EXPECT(shows("abcdefghij\033[1;3H\033[2@", "ab  cdefgh", 2, 0));
    EXPECT(shows("abcdefghij\033[1;3H\033[2P", "abefghij", 2, 0));
    EXPECT(shows("abcdefghij\033[1;3H\033[99P", "ab", 2, 0));
    EXPECT(shows("abcdefghij\033[1;3H\033[4hXY\033[4lZ", "abXYZdefgh", 5, 0));

    /* A program that reads keys draws its own screen: a new line at the bottom is one row, whatever the size. */
    start(10, 12);
    for (int i = 0; i < 12; i++)
        out("x\n");
    EXPECT(g_s.cy == 9 && g_s.scroll_rows == 3 && g_s.scrolls == 1);
    g_tty.flags &= ~TTY_ICANON;
    out("\033[12;1H\n");
    EXPECT(g_s.cy == 11 && g_s.scrolls == 2);
    g_tty.flags = TTY_DEFAULT_MODES;
    /* Before the terminal is set up its modes are all zero, and nobody draws. */
    g_tty = (struct tty){ 0 };
    out("\033[12;1H\n");
    EXPECT(g_s.cy == 9);
    g_tty = (struct tty){ .flags = TTY_DEFAULT_MODES, .name = "console" };
}

static void test_colours(void)
{
    static const struct { const char *s; uint8_t attr; } c[] = {
        { "", 0x07 }, { "\033[31m", 0x01 }, { "\033[1;31m", 0x09 }, { "\033[1m\033[31m\033[22m", 0x01 },
        { "\033[91m", 0x09 }, { "\033[41m", 0x17 }, { "\033[101m", 0x97 }, { "\033[7m", 0x70 },
        { "\033[31;44;7m", 0x14 }, { "\033[7;27m", 0x07 }, { "\033[4m", 0x06 }, { "\033[4;24m", 0x07 },
        { "\033[4;32m", 0x02 }, { "\033[2m", 0x08 }, { "\033[1m", 0x0f }, { "\033[31;44m\033[m", 0x07 },
        { "\033[31;44m\033[39;49m", 0x07 }, { "\033[0;10;1;7m", 0x70 }, { "\033[5m", 0x07 },
        { "\033[38;5;1m", 0x01 }, { "\033[38;5;12m", 0x0c }, { "\033[48;5;4m", 0x47 }, { "\033[38;5;196m", 0x09 },
        { "\033[38;5;21m", 0x0c }, { "\033[38;5;28m", 0x02 }, { "\033[38;5;232m", 0x00 }, { "\033[38;5;240m", 0x08 },
        { "\033[38;5;250m", 0x07 }, { "\033[38;5;255m", 0x0f }, { "\033[38;5;999m", 0x0f },
        { "\033[38;2;255;0;0m", 0x09 }, { "\033[0;1;38;2;0;0;128;48;2;128;128;0m", 0x3c },
        { "\033[38;5m", 0x00 }, { "\033[38m", 0x07 }, { "\033[>4;1m", 0x07 }, { "\033[4:3m", 0x07 }, { "\033[?1m", 0x07 },
    };
    for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        start(10, 5);
        out(c[i].s);
        out("x");
        if (attr_at(0, 0) != c[i].attr)
            printf("  colour %u: %02x, not %02x\n", i, attr_at(0, 0), c[i].attr);
        EXPECT(attr_at(0, 0) == c[i].attr && in_step());
    }
}

static void test_characters(void)
{
    /* The VT100's set, as terminfo's enacs, smacs and rmacs reach it, and by G0. */
    EXPECT(shows("\033)0lqk\016lqk\017lqk", "lqk\x82\x80\x83lqk", 9, 0));
    EXPECT(shows("\033(0lqk\033(Blqk", "\x82\x80\x83lqk", 6, 0));
    EXPECT(shows("\033(0a`fg~yz{|", "\x91\x97\x98\x99\x9a\x9b\x9c\x9e\x9d", 9, 0));
    EXPECT(shows("\033(0\033cq", "q", 1, 0));
    /* UTF-8: a character a cell, whatever its bytes. */
    EXPECT(shows("\xe2\x94\x8c\xe2\x94\x80\xe2\x95\x97x", "\x82\x80\x83x", 4, 0));   /* a double corner is a corner */
    EXPECT(shows("\xc3\xa9z", "\x7fz", 2, 0));                                      /* no glyph: a box */
    EXPECT(shows("\xe2\x80\x9cq\xe2\x80\x9d \xe2\x80\x93", "\"q\" -", 5, 0));
    EXPECT(shows("e\xcc\x81z", "ez", 2, 0));                                        /* a mark takes no cell */
    EXPECT(shows("\xe4\xb8\xad\xf0\x9f\x98\x80z", "\x7f\x7f\x7f\x7fz", 5, 0));      /* and a wide one two */
    /* Not UTF-8: a box for each piece, and what follows is read. */
    EXPECT(shows("\xa9z", "\x7fz", 2, 0));
    EXPECT(shows("\xe2\x94z", "\x7fz", 2, 0));
    EXPECT(shows("\xc0\x80z", "\x7f\x7fz", 3, 0));
    EXPECT(shows("\xed\xa0\x80z", "\x7fz", 2, 0));
    EXPECT(shows("\xf4\x90\x80\x80z", "\x7fz", 2, 0));
    start(10, 5);
    out("\xe2");
    out("\x94");
    out("\x80");
    EXPECT(g_s.cx == 1 && (uint8_t)g_text[0] == 0x80);
    /* Every glyph a cell can name is in the face, and a cell names every character's. */
    for (unsigned cp = 0; cp < 0x30000; cp++) {
        uint32_t cell = font_cell(cp);
        EXPECT((cell >= 0x20 && cell < 0x80) || (cell >= 0x80 && cell < 0x80 + FONT_EXTRA));
    }
    EXPECT(font_index(0x80) == FONT_LAST - FONT_FIRST + 1 && font_index(0x7f) == FONT_BOX);
    EXPECT(font_index((unsigned char)(0x80 + FONT_EXTRA)) == FONT_BOX && font_glyph(FONT_GLYPHS) == font_glyph(FONT_BOX));
}

static void test_ignored(void)
{
    EXPECT(shows("a\033[?1049hb\033[?2004hc\033[>cd\033[6ne\033[5 qf", "abcdef", 6, 0));
    EXPECT(shows("a\033]0;t\007b\033]0;t\033\\c\033Pq#0\033\\d\033_x\033\\e\033]R\007f", "abcdef", 6, 0));
    EXPECT(shows("a\033Hb\033=c\033>d\033%Ge\033#8f", "abcdef", 6, 0));
    EXPECT(shows("a\033[1\nb", "a|b", 1, 1));
    EXPECT(shows("a\033]0;never\nb", "a|b", 1, 1));
    EXPECT(shows("a\001\002\007\177b", "ab", 2, 0));
    start(10, 5);
    out("ab\033[?25l");
    EXPECT(in_step() && (g_s.flags & 16) && g_shown[2].attr == 0x07);
    out("\033[?25h");
    EXPECT(in_step() && g_shown[2].attr == 0x70);
}

/* Any bytes at all, on any screen: nothing is out of bounds (the sanitizers' part) and the pixels keep up. */
static void test_any(void)
{
    static const char *const bits[] = {
        "\033[", "\033", ";", "H", "J", "K", "m", "r", "L", "M", "P", "@", "X", "S", "T", "A", "B", "C", "D", "\n", "\r",
        "\t", "\b", "\v", "\0337", "\0338", "\033M", "\033c", "\033(0", "\033(B", "\016", "\017", "?25l", "?25h", "?7l",
        "?7h", "4h", "4l", "1", "2", "3", "7", "10", "99", "9999999999", "hello", "world, long enough to wrap around", "\xe2\x94\x80",
        "\xe4\xb8\xad", "\xff", "\xe2", "\033]", "\007", "\033\\", "31", "44", "38;5;9",
    };
    srand(20261224);
    for (int run = 0; run < 400; run++) {
        start(1 + (uint32_t)rand() % COLS_MAX, 1 + (uint32_t)rand() % ROWS_MAX);
        g_tty.flags = rand() % 2 ? TTY_DEFAULT_MODES : TTY_OPOST;
        for (int i = 0; i < 200; i++) {
            out(bits[(unsigned)rand() % (sizeof(bits) / sizeof(bits[0]))]);
            EXPECT(in_step());
        }
    }
    g_tty.flags = TTY_DEFAULT_MODES;
}

/* A screen of another size takes over: the text, the colours, the cursor and the modes. */
static void test_carry(void)
{
    static char other_text[COLS_MAX * ROWS_MAX * 2];
    start(20, 5);
    out("one\ntwo\n\033[31mthree\033[2;4r\033[4;9H\033[?7l\033[1;3");
    struct fbcon_screen old = g_s;
    memcpy(other_text, g_text, sizeof(other_text));
    old.text = other_text;
    start(12, 3);
    fbcon_screen_carry(&g_s, &old);
    EXPECT(strcmp(screen(), "two|three") == 0 && g_s.cx == 8 && g_s.cy == 2 && in_step() && attr_at(0, 1) == 0x01);
    EXPECT(g_s.top == 0 && g_s.bottom == 3);
    out("4mxyzw!");   /* the sequence goes on, the colour is blue, and the last column does not wrap */
    EXPECT(strcmp(screen(), "two|three|        xyz!") == 0 && attr_at(8, 2) == 0x0c && in_step());
}

/* ---- the keys ---- */

static bool sends(uint8_t mods, uint8_t usage, const char *want, size_t n)
{
    uint8_t down[8] = { mods, 0, usage }, up[8] = { 0 };
    g_in_n = 0;
    uint32_t r = console_key_report(down, up);
    bool usb = g_in_n == n && memcmp(g_in, want, n) == 0 && r == (n ? 1u : 0x100u);
    EXPECT(console_key_report(up, down) == 0 && g_in_n == n && g_timer == NULL);
    /* The same key on a PS/2 keyboard. */
    g_in_n = 0;
    for (unsigned b = 0; b < 8; b++)
        if (mods & (1u << b))
            console_key((uint8_t)(0xe0 + b), true);
    console_key(usage, true);
    console_key(usage, false);
    for (unsigned b = 0; b < 8; b++)
        if (mods & (1u << b))
            console_key((uint8_t)(0xe0 + b), false);
    bool ps2 = g_in_n == n && memcmp(g_in, want, n) == 0;
    if (!usb || !ps2)
        printf("  key %02x with %02x sent %zu byte(s): %.*s\n", usage, mods, g_in_n, (int)g_in_n, g_in);
    return usb && ps2;
}
#define SENDS(mods, usage, want) EXPECT(sends(mods, usage, want, sizeof(want) - 1))
#define NOTHING(mods, usage) EXPECT(sends(mods, usage, "", 0))

static void test_keys(void)
{
    SENDS(0, 0x04, "a"); SENDS(0x02, 0x04, "A"); SENDS(0x20, 0x1d, "Z"); SENDS(0x01, 0x06, "\003"); SENDS(0x10, 0x07, "\004");
    SENDS(0, 0x1e, "1"); SENDS(0x02, 0x1f, "@"); SENDS(0, 0x38, "/"); SENDS(0x02, 0x38, "?"); SENDS(0, 0x31, "\\");
    SENDS(0, 0x28, "\r"); SENDS(0, 0x58, "\r"); SENDS(0, 0x29, "\033"); SENDS(0, 0x2a, "\177"); SENDS(0, 0x2b, "\t");
    SENDS(0x02, 0x2b, "\033\t"); SENDS(0x04, 0x05, "\033b"); SENDS(0x40, 0x2a, "\033\177"); SENDS(0x05, 0x05, "\033\002");
    SENDS(0x01, 0x2c, "\0"); SENDS(0x01, 0x31, "\034"); SENDS(0x01, 0x2f, "\033"); SENDS(0x01, 0x30, "\035"); SENDS(0x03, 0x2d, "\037");
    /* terminfo's linux: kcuu1 to kf20. */
    SENDS(0, 0x52, "\033[A"); SENDS(0, 0x51, "\033[B"); SENDS(0, 0x4f, "\033[C"); SENDS(0, 0x50, "\033[D");
    SENDS(0, 0x4a, "\033[1~"); SENDS(0, 0x49, "\033[2~"); SENDS(0, 0x4c, "\033[3~"); SENDS(0, 0x4d, "\033[4~");
    SENDS(0, 0x4b, "\033[5~"); SENDS(0, 0x4e, "\033[6~"); SENDS(0, 0x3a, "\033[[A"); SENDS(0, 0x3e, "\033[[E");
    SENDS(0, 0x3f, "\033[17~"); SENDS(0, 0x43, "\033[21~"); SENDS(0, 0x44, "\033[23~"); SENDS(0, 0x45, "\033[24~");
    SENDS(0x02, 0x3a, "\033[25~"); SENDS(0x02, 0x3c, "\033[28~"); SENDS(0x02, 0x41, "\033[34~"); NOTHING(0x02, 0x42);
    SENDS(0x01, 0x52, "\033[A");
    /* The keypad: digits, and with Shift or without Num Lock the keys above it. */
    SENDS(0, 0x59, "1"); SENDS(0, 0x61, "9"); SENDS(0, 0x62, "0"); SENDS(0, 0x63, "."); SENDS(0, 0x57, "+");
    SENDS(0x02, 0x5f, "\033[1~"); SENDS(0x02, 0x60, "\033[A"); SENDS(0x02, 0x63, "\033[3~"); SENDS(0x02, 0x5d, "\033[G");
    SENDS(0, 0x64, "<"); SENDS(0x02, 0x64, ">");
    NOTHING(0x01, 0x36); NOTHING(0, 0x46); NOTHING(0, 0x48); NOTHING(0, 0x65); NOTHING(0, 0xa0);

    /* Caps Lock: letters alone, both keyboards, once for as long as it is held. */
    uint8_t none[8] = { 0 }, caps[8] = { 0, 0, 0x39 }, num[8] = { 0, 0, 0x53 };
    g_in_n = 0;
    EXPECT(console_key_report(caps, none) == 0 && console_key_report(none, caps) == 0 && g_in_n == 0 && g_timer == NULL);
    SENDS(0, 0x04, "A"); SENDS(0x02, 0x04, "a"); SENDS(0, 0x1e, "1"); SENDS(0x01, 0x04, "\001");
    console_key(0x39, true);
    console_key(0x39, true);   /* the keyboard's own repeat */
    console_key(0x39, false);
    SENDS(0, 0x04, "a");
    (void)console_key_report(num, none);
    (void)console_key_report(none, num);
    SENDS(0, 0x59, "\033[4~"); SENDS(0x02, 0x59, "1");
    console_key(0x53, true);
    console_key(0x53, false);
    SENDS(0, 0x59, "1");
}

static void test_repeat(void)
{
    uint8_t none[8] = { 0 }, a[8] = { 0, 0, 0x04 }, ab[8] = { 0, 0, 0x04, 0x05 }, b[8] = { 0, 0, 0x05 }, B[8] = { 2, 0, 0x05 };
    g_in_n = 0;
    EXPECT(console_key_report(a, none) == 1);
    pass(490);
    EXPECT(g_in_n == 1);                          /* a key pressed and let go is one character */
    pass(20);
    EXPECT(g_in_n == 2);
    pass(330);
    EXPECT(g_in_n == 12 && memcmp(g_in, "aaaaaaaaaaaa", 12) == 0);
    /* Another key: the last one pressed repeats, from the beginning. */
    g_in_n = 0;
    EXPECT(console_key_report(ab, a) == 1);
    pass(490);
    EXPECT(g_in_n == 1 && g_in[0] == 'b');
    pass(45);
    EXPECT(console_key_report(b, ab) == 0);       /* the first let go changes nothing */
    pass(33);
    EXPECT(g_in_n == 4);
    EXPECT(console_key_report(B, b) == 0);        /* Shift goes down: what repeats is shifted */
    pass(33);
    EXPECT(g_in_n == 5 && memcmp(g_in, "bbbbB", 5) == 0);
    EXPECT(console_key_report(none, B) == 0 && g_timer == NULL);
    pass(1000);
    EXPECT(g_in_n == 5);
    /* The keyboard is pulled out, or a program takes it. */
    (void)console_key_report(a, none);
    console_keys_up();
    EXPECT(g_timer == NULL);
    pass(1000);
    EXPECT(g_in_n == 6);
    /* A timer already on its way when the key is let go, and when another is pressed. */
    (void)console_key_report(a, none);
    struct timer *t = g_timer;
    g_timer = NULL;
    g_now = g_due;
    (void)console_key_report(none, a);
    t->fn(t, t->arg);
    EXPECT(g_in_n == 7 && g_timer == NULL);
    (void)console_key_report(a, none);
    g_timer = NULL;
    g_now = g_due;
    (void)console_key_report(ab, a);
    t->fn(t, t->arg);
    EXPECT(g_in_n == 9 && g_timer != NULL);
    (void)console_key_report(none, ab);
    /* A program opens /dev/input with the key still down, and closes it. */
    (void)console_key_report(a, none);
    pass(510);
    EXPECT(g_in_n == 11);
    g_taken = true;
    pass(1000);
    EXPECT(g_in_n == 11 && g_timer == NULL);
    g_taken = false;
    pass(1000);
    EXPECT(g_in_n == 11);
    (void)console_key_report(none, a);
    g_in_n = 9;
    /* While the self-test types. */
    console_keys_still(true);
    (void)console_key_report(a, none);
    EXPECT(g_timer == NULL && g_in_n == 10);
    (void)console_key_report(none, a);
    console_keys_still(false);
}

static void test_output(void)
{
    char big[300], want[300];
    for (unsigned i = 0; i < sizeof(big); i++) {
        big[i] = i % 7 == 0 ? '\n' : 'x';
        want[i] = i % 7 == 0 ? '\v' : 'x';
    }
    g_out_n = g_out_calls = 0;
    tty_console_output(&g_tty, big, sizeof(big));
    EXPECT(g_out_calls == 1 && g_out_n == sizeof(big) && memcmp(g_out, big, sizeof(big)) == 0);
    g_tty.flags &= ~TTY_OPOST;
    g_out_n = 0;
    tty_console_output(&g_tty, big, sizeof(big));
    EXPECT(g_out_n == sizeof(big) && memcmp(g_out, want, sizeof(big)) == 0);
    g_tty.flags = TTY_DEFAULT_MODES;
}

int main(void)
{
    static const struct host_test tests[] = {
        { "erase", test_erase },
        { "moves", test_moves },
        { "lines", test_lines },
        { "colours", test_colours },
        { "characters", test_characters },
        { "ignored", test_ignored },
        { "any", test_any },
        { "carry", test_carry },
        { "keys", test_keys },
        { "repeat", test_repeat },
        { "output", test_output },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
