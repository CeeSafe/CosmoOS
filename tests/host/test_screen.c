/*
 * test_screen.c - The screen and the input for one program: /dev/display (kernel-services/input/display.cee) and
 * /dev/input (input.cee) whole. The console, a display driver and the program are the test's.
 *
 * The driver frees a frame as soon as display_attach has moved to the next one, or display_detach has returned, as
 * virtio_gpu does: with the sanitizer a write that comes later is a failure. The console is a model that says which
 * surface it draws on. The boot test of the same is tests/boot/display_test.py; here are the orders that QEMU cannot be
 * made to go through, no memory at each place, and a panic while a program has the screen.
 */

#include "harness.h"

#include <kernel/bootinfo.h>
#include <kernel/console.h>
#include <kernel/cred.h>
#include <kernel/errno.h>
#include <kernel/fbcon.h>
#include <kernel/mutex.h>
#include <kernel/sched.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>
#include <kernel/wait.h>
#include <uapi/cosmo/syscall.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the kernel's side ---- */

void mutex_init(struct mutex *m, const char *name) { (void)name; memset(m, 0, sizeof(*m)); }
static unsigned g_mutex_held;
void mutex_lock(struct mutex *m) { (void)m; EXPECT(g_mutex_held == 0 && harness_locks_held() == 0); g_mutex_held++; }
void mutex_unlock(struct mutex *m) { (void)m; EXPECT(g_mutex_held == 1); g_mutex_held--; }

static bool g_root = true, g_panic;
const struct credentials *cred_current(void) { return NULL; }
bool cred_has(const struct credentials *c, uint32_t p) { (void)c; EXPECT(p == PRIV_SYS_ADMIN); return g_root; }
bool console_in_panic_mode(void) { return g_panic; }

static long g_live, g_allocs, g_fail_at;
vaddr_t vm_kernel_alloc(size_t size, unsigned flags, vm_prot_t prot)
{
    EXPECT(flags == VM_KALLOC_POPULATE && prot == VM_PROT_RW && size % 4096 == 0);
    if (++g_allocs == g_fail_at)
        return 0;
    g_live++;
    return (vaddr_t)malloc(size);
}
void vm_kernel_free(vaddr_t va) { g_live--; free((void *)va); }

static const struct chrdev_ops *g_display, *g_input;
int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    (void)priv; (void)out;
    EXPECT(mode == 0600);
    if (strcmp(path, "/dev/display") == 0)
        g_display = ops;
    else if (strcmp(path, "/dev/input") == 0)
        g_input = ops;
    return 0;
}
int file_set_nonblock(struct file *f, int on) { (void)f; return on; }
static unsigned g_wakes;
static struct waitqueue *g_queue;
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)name; g_queue = wq; }
unsigned waitqueue_wake_all(struct waitqueue *wq) { EXPECT(wq == g_queue && harness_locks_held() == 0); return g_wakes++; }
void dsp_dev_init(void);
void dsp_dev_init(void) { }
void alsa_dev_init(void);
void alsa_dev_init(void) { }
void i8042_init(void);
void i8042_init(void) { }

/* ---- the console: which surface it draws on ---- */

static struct bootinfo_framebuffer g_boot_fb;
static uint8_t *g_boot;                        /* the firmware's framebuffer, or NULL */
static const struct fbcon_surface *g_shown;    /* NULL: the boot framebuffer, or nothing */
static int g_attach_error;
static uint32_t g_dmg0, g_dmg1;

const struct bootinfo_framebuffer *bootinfo_framebuffer(void) { return g_boot != NULL ? &g_boot_fb : NULL; }
bool fbcon_geometry(struct fbcon_geometry *out)
{
    memset(out, 0, sizeof(*out));
    if (g_shown == NULL && g_boot == NULL)
        return false;
    out->surface = g_shown != NULL;
    out->bytes_pp = g_boot_fb.bpp / 8;
    out->base = g_shown != NULL ? g_shown->base : g_boot;
    out->width = g_shown != NULL ? g_shown->width : g_boot_fb.width;
    out->height = g_shown != NULL ? g_shown->height : g_boot_fb.height;
    out->pitch = g_shown != NULL ? g_shown->pitch : g_boot_fb.pitch;
    return true;
}
/* The console draws all of what it is given: 0x11 in every byte. */
int fbcon_attach(const struct fbcon_surface *s)
{
    if (g_attach_error != 0)
        return g_attach_error;
    EXPECT(s->base != NULL && s->bpp == 32 && s->pitch >= s->width * 4 && s->panic_flush != NULL);
    memset(s->base, 0x11, (size_t)s->pitch * s->height);
    g_shown = s;
    g_dmg0 = 0;
    g_dmg1 = s->height;
    return 0;
}
void fbcon_detach(const struct fbcon_surface *s)
{
    if (g_shown != s || g_panic)
        return;
    g_shown = NULL;
    if (g_boot != NULL)
        memset(g_boot, 0x11, (size_t)g_boot_fb.pitch * g_boot_fb.height);
}
bool fbcon_take_damage(const struct fbcon_surface *s, uint32_t *y0, uint32_t *y1)
{
    if (g_shown != s || g_dmg0 == g_dmg1)
        return false;
    *y0 = g_dmg0;
    *y1 = g_dmg1;
    g_dmg0 = g_dmg1 = 0;
    return true;
}

/* ---- the driver ---- */

static uint32_t g_flush0, g_flush1;
static unsigned g_flushes;
static void *g_flush_arg;
static bool driver_flush(void *arg, uint32_t y0, uint32_t y1)
{
    g_flushes++;
    g_flush_arg = arg;
    g_flush0 = y0;
    g_flush1 = y1;
    return true;
}
static struct fbcon_surface *frame(uint32_t w, uint32_t h, uint32_t pitch)
{
    struct fbcon_surface *s = calloc(1, sizeof(*s));
    *s = (struct fbcon_surface){
        .base = malloc((size_t)pitch * h), .width = w, .height = h, .pitch = pitch, .bpp = 32, .red_shift = 16, .red_bits = 8,
        .green_shift = 8, .green_bits = 8, .blue_shift = 0, .blue_bits = 8, .panic_flush = driver_flush, .arg = s,
    };
    memset(s->base, 0xee, (size_t)pitch * h);
    return s;
}
static void frame_free(struct fbcon_surface *s)
{
    free(s->base);
    memset(s, 0xdd, sizeof(*s));
    free(s);
}

/* ---- the program ---- */

static struct file g_file;
static int open_it(const struct chrdev_ops *ops) { return ops->open(NULL, &g_file); }
static int64_t put(uint64_t where, uint8_t value, size_t n)
{
    uint8_t *b = malloc(8 + n);   /* exactly: the sanitizer sees a read past it */
    memcpy(b, &where, 8);
    memset(b + 8, value, n);
    int64_t rc = g_display->write_file(NULL, &g_file, 0, b, 8 + n);
    free(b);
    return rc;
}
static uint64_t rect(uint64_t x, uint64_t y, uint64_t w, uint64_t h) { return x | y << 16 | w << 32 | h << 48; }
struct shape { uint32_t width, height, pitch; uint8_t red, green, blue, change; };
static struct shape look(void)
{
    struct shape s;
    EXPECT(sizeof(s) == 16 && g_display->read_file(NULL, &g_file, 0, &s, 15) == -EINVAL);
    EXPECT(g_display->read_file(NULL, &g_file, 0, &s, sizeof(s)) == 16);
    return s;
}
static bool all(const uint8_t *p, uint8_t v, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (p[i] != v)
            return false;
    return true;
}
/* Whether the screen is `v` in the rectangle and `rest` elsewhere. */
static bool only(const uint8_t *p, uint32_t pitch, uint32_t height, const uint32_t r[4], uint8_t v, uint8_t rest)
{
    for (uint32_t y = 0; y < height; y++)
        for (uint32_t x = 0; x < pitch; x++) {
            bool in = y >= r[1] && y < r[1] + r[3] && x >= r[0] * 4 && x < (r[0] + r[2]) * 4;
            if (p[y * pitch + x] != (in ? v : rest))
                return false;
        }
    return true;
}
static unsigned events(uint8_t kind)
{
    uint8_t e[8];
    unsigned n = 0;
    while (g_input->read_file(NULL, &g_file, 0, e, 8) == 8)
        n += e[0] == kind;
    return n;
}
static void boot_screen(uint32_t w, uint32_t h, uint32_t pitch)
{
    free(g_boot);
    g_boot = NULL;
    if (w == 0)
        return;
    g_boot = malloc((size_t)pitch * h);
    memset(g_boot, 0x11, (size_t)pitch * h);
    g_boot_fb = (struct bootinfo_framebuffer){ .width = w, .height = h, .pitch = pitch, .bpp = 32, .red_shift = 0,
        .red_bits = 8, .green_shift = 8, .green_bits = 8, .blue_shift = 16, .blue_bits = 8 };
}

/* Nobody holds the screen: a driver's calls are fbcon's. */
static void test_console(void)
{
    struct fbcon_surface *a = frame(64, 20, 256);
    uint32_t y0, y1;
    EXPECT(open_it(g_display) == -ENODEV && g_live == 0);
    EXPECT(display_attach(a) == 0 && g_shown == a);
    EXPECT(display_take_damage(a, &y0, &y1) && y0 == 0 && y1 == 20 && !display_take_damage(a, &y0, &y1));
    g_attach_error = -ENOMEM;
    struct fbcon_surface *b = frame(32, 10, 128);
    EXPECT(display_attach(b) == -ENOMEM && g_shown == a);
    g_attach_error = 0;
    frame_free(b);
    display_detach(a);
    EXPECT(g_shown == NULL && open_it(g_display) == -ENODEV);
    frame_free(a);
}

/* The boot framebuffer, as before there was a driver: its writes, its edges, its end. */
static void test_boot(void)
{
    boot_screen(50, 12, 208);   /* 8 bytes of a row are not shown */
    g_boot_fb.bpp = 16;         /* not a screen for programs */
    EXPECT(open_it(g_display) == -ENODEV);
    g_boot_fb.bpp = 32;
    g_root = false;
    EXPECT(open_it(g_display) == -EPERM);
    g_root = true;
    EXPECT(open_it(g_display) == 0 && open_it(g_display) == -EBUSY && g_live == 1);
    EXPECT(g_shown != NULL && g_shown->width == 50 && g_shown->pitch == 208 && g_shown->red_shift == 0 && g_shown->blue_shift == 16);
    EXPECT(all(g_boot, 0x11, 208 * 12));   /* until the program draws, the console's last picture */
    struct shape s = look();
    EXPECT(s.width == 50 && s.height == 12 && s.pitch == 208 && s.red == 0 && s.green == 8 && s.blue == 16);
    EXPECT(put(0, 0x22, 208 * 12) == 8 + 208 * 12 && all(g_boot, 0x22, 208 * 12));
    EXPECT(put(1, 0x33, 208 * 12) == -EINVAL && put(208 * 12, 0x33, 1) == -EINVAL && put(208 * 12 + 1, 0x33, 0) == -EINVAL);
    EXPECT(put(0xffffffff, 0x33, 4) == -EINVAL && put(208 * 12, 0x33, 0) == 8);
    uint8_t few[7] = { 0 };
    EXPECT(g_display->write_file(NULL, &g_file, 0, few, 7) == -EINVAL && all(g_boot, 0x22, 208 * 12));
    const uint32_t r[4] = { 47, 3, 3, 9 };   /* to the last column and the last row */
    EXPECT(put(rect(47, 3, 3, 9), 0x44, 3 * 9 * 4) == 8 + 108 && only(g_boot, 208, 12, r, 0x44, 0x22));
    EXPECT(put(rect(48, 3, 3, 9), 0x55, 108) == -EINVAL && put(rect(47, 4, 3, 9), 0x55, 108) == -EINVAL);
    EXPECT(put(rect(47, 3, 3, 9), 0x55, 104) == -EINVAL && put(rect(47, 3, 3, 9), 0x55, 112) == -EINVAL);
    EXPECT(put(rect(65535, 65535, 65535, 65535), 0x55, 4) == -EINVAL && put(rect(0, 0, 0, 5), 0x55, 4) == -EINVAL);
    EXPECT(put(rect(0, 0, 5, 0), 0x55, 0) == 8 && only(g_boot, 208, 12, r, 0x44, 0x22));
    g_display->release(NULL, &g_file);
    EXPECT(g_shown == NULL && g_live == 0 && all(g_boot, 0x11, 208 * 12));
}

/* A driver's screen, over a boot framebuffer and with none. */
static void test_driver(bool boot)
{
    boot_screen(boot ? 50 : 0, 12, 208);
    struct fbcon_surface *a = frame(64, 20, 256);
    uint32_t y0, y1;
    EXPECT(display_attach(a) == 0);
    EXPECT(open_it(g_display) == 0 && g_shown != a && g_shown->width == 64 && g_shown->height == 20);
    EXPECT(open_it(g_input) == 0 && events(3) == 0);
    struct shape s = look();
    uint8_t change = s.change;
    EXPECT(s.width == 64 && s.height == 20 && s.pitch == 256 && s.red == 16 && s.green == 8 && s.blue == 0);
    EXPECT(!display_take_damage(a, &y0, &y1));
    /* What was written, once, as one band; the console's own rows never. */
    g_dmg0 = 1, g_dmg1 = 2;
    EXPECT(put(rect(60, 4, 4, 2), 0x44, 32) == 40 && put(256 * 9 + 8, 0x55, 256) == 264);
    EXPECT(display_take_damage(a, &y0, &y1) && y0 == 4 && y1 == 11 && !display_take_damage(a, &y0, &y1));
    EXPECT(put(rect(0, 9, 1, 2), 0x44, 8) == 16 && put(rect(0, 3, 1, 1), 0x44, 4) == 12 && put(rect(0, 5, 1, 1), 0x44, 4) == 12);
    EXPECT(display_take_damage(a, &y0, &y1) && y0 == 3 && y1 == 11);
    EXPECT(put(rect(0, 1, 1, 1), 0x44, 4) == 12 && display_take_damage(a, &y0, &y1) && y0 == 1 && y1 == 2);
    EXPECT(put(256 * 20, 0, 0) == 8 && !display_take_damage(a, &y0, &y1));

    /* The driver's next frame: black, all of it to show, and the program is told. */
    struct fbcon_surface *b = frame(100, 30, 400);
    EXPECT(put(0, 0x66, 4) == 12 && display_attach(b) == 0);
    frame_free(a);
    EXPECT(g_live == 1 && g_shown->width == 100 && g_shown->height == 30 && events(3) == 1);
    s = look();
    EXPECT(s.width == 100 && s.height == 30 && s.pitch == 400 && s.change == (uint8_t)(change + 1));
    EXPECT(all(b->base, 0, 400 * 30) && display_take_damage(b, &y0, &y1) && y0 == 0 && y1 == 30);
    EXPECT(put(0, 0x77, 400 * 30) == 8 + 400 * 30 && all(b->base, 0x77, 400 * 30));

    /* No memory for the next one's cover: the driver keeps the frame it has, and so does the program. */
    struct fbcon_surface *c = frame(64, 20, 256);
    g_fail_at = g_allocs + 1;
    EXPECT(display_attach(c) == -ENOMEM && look().width == 100 && events(3) == 0 && put(0, 0x78, 4) == 12);
    g_attach_error = -EBUSY;
    EXPECT(display_attach(c) == -EBUSY && look().width == 100 && g_live == 1 && put(0, 0x78, 4) == 12);
    g_attach_error = 0;
    frame_free(c);

    /* The driver goes: the boot framebuffer, or no screen until one comes. */
    display_detach(b);
    frame_free(b);
    EXPECT(events(3) == 1 && g_live == 1);
    if (boot) {
        EXPECT(look().width == 50 && all(g_boot, 0, 208 * 12) && put(0, 0x22, 208 * 12) == 8 + 208 * 12);
        EXPECT(all(g_boot, 0x22, 208 * 12));
    } else {
        EXPECT(put(0, 0x22, 4) == -ENODEV && put(rect(0, 0, 1, 1), 0x22, 4) == -ENODEV);
    }
    struct fbcon_surface *d = frame(64, 20, 256);
    EXPECT(display_attach(d) == 0 && events(3) == 1 && put(0, 0x22, 4) == 12 && look().width == 64);

    /* The end: the console has the driver's screen again. */
    g_display->release(NULL, &g_file);
    EXPECT(g_shown == d && g_live == 0 && all(d->base, 0x11, 256 * 20));
    EXPECT(display_take_damage(d, &y0, &y1) && y0 == 0 && y1 == 20);
    /* No memory to give it back: it goes on in the cover, and the next program gets the screen all the same. */
    EXPECT(open_it(g_display) == 0);
    g_attach_error = -ENOMEM;
    g_display->release(NULL, &g_file);
    g_attach_error = 0;
    EXPECT(g_live == 1 && open_it(g_display) == 0 && g_live == 1 && put(0, 0x22, 4) == 12);
    g_display->release(NULL, &g_file);
    EXPECT(g_shown == d && g_live == 0);
    /* Or another driver's screen does, or its own goes: the console leaves the cover, and nothing of either is kept. */
    for (int again = 0; again < 2; again++) {
        EXPECT(open_it(g_display) == 0);
        g_attach_error = -ENOMEM;
        g_display->release(NULL, &g_file);
        g_attach_error = 0;
        EXPECT(g_live == 1 && g_shown != d && g_shown != NULL);
        if (again == 0) {
            struct fbcon_surface *e = frame(48, 10, 192);
            EXPECT(display_attach(e) == 0 && g_shown == e && g_live == 0);
            display_detach(e);
            frame_free(e);
            EXPECT(g_shown == NULL && display_attach(d) == 0 && g_shown == d);
        } else {
            const struct fbcon_surface *left = g_shown;
            g_flushes = 0;
            display_detach(d);
            EXPECT(g_shown == NULL && g_live == 0 && left->panic_flush != NULL);
            left->panic_flush(left->arg, 0, 1);
            EXPECT(g_flushes == 0 && display_attach(d) == 0 && g_shown == d);
        }
    }
    /* No memory at an open: refused, and not held. */
    g_fail_at = g_allocs + 1;
    EXPECT(open_it(g_display) == -ENOMEM && g_shown == d && open_it(g_display) == 0);
    g_display->release(NULL, &g_file);
    display_detach(d);
    frame_free(d);
    g_input->release(NULL, &g_file);
    EXPECT(g_live == 0 && g_shown == NULL);
}

/* The device's readers wait for an event of any kind. */
static void test_input(void)
{
    bool input_pointer(uint8_t buttons, int16_t dx, int16_t dy, int8_t wheel);
    bool input_key(uint8_t usage, bool down);
    uint8_t e[24];
    g_wakes = 0;
    EXPECT(!input_key(4, true) && g_wakes == 0);
    EXPECT(open_it(g_input) == 0 && g_input->poll_wq(NULL, &g_file, 1) == g_queue && g_input->ready(NULL, &g_file) == 0);
    EXPECT(input_key(4, true) && g_wakes == 1 && g_input->ready(NULL, &g_file) == COSMO_IO_READABLE);
    EXPECT(input_pointer(1, -3, 300, -1) && g_wakes == 2);
    EXPECT(g_input->read_file(NULL, &g_file, 0, e, sizeof(e)) == 16 && g_input->ready(NULL, &g_file) == 0);
    const uint8_t want[16] = { 1, 4, 1, 0, 0, 0, 0, 0, 2, 1, 0, 0xff, 0xfd, 0xff, 0x2c, 0x01 };
    EXPECT(memcmp(e, want, 16) == 0);
    EXPECT(g_input->set_nonblock(NULL, &g_file, 1) == 1);
    g_input->release(NULL, &g_file);
}

/* A panic while a program has the screen: the console's rows go over its picture, and nothing is freed any more. */
static void test_panic(void)
{
    boot_screen(50, 12, 208);
    struct fbcon_surface *a = frame(64, 20, 256);
    EXPECT(display_attach(a) == 0 && open_it(g_display) == 0 && put(0, 0x22, 256 * 20) == 8 + 256 * 20);
    const struct fbcon_surface *cover = g_shown;
    g_panic = true;
    memset(cover->base, 0x99, 256 * 20);
    EXPECT(cover->panic_flush(cover->arg, 5, 7) && g_flushes == 1 && g_flush_arg == a && g_flush0 == 5 && g_flush1 == 7);
    const uint32_t r[4] = { 0, 5, 64, 2 };
    EXPECT(only(a->base, 256, 20, r, 0x99, 0x22));
    EXPECT(cover->panic_flush(cover->arg, 19, 400) && g_flush0 == 19 && g_flush1 == 20 && cover->panic_flush(cover->arg, 20, 21));
    EXPECT(g_flushes == 2);
    display_detach(a);
    EXPECT(g_shown == cover && g_live == 1);
    g_panic = false;
    g_display->release(NULL, &g_file);
    display_detach(a);
    frame_free(a);
    /* And on the boot framebuffer. */
    EXPECT(open_it(g_display) == 0 && put(0, 0x22, 208 * 12) == 8 + 208 * 12);
    memset(g_shown->base, 0x99, 208 * 12);
    EXPECT(g_shown->panic_flush(g_shown->arg, 0, 1) && all(g_boot, 0x99, 208) && all(g_boot + 208, 0x22, 208 * 11));
    EXPECT(g_flushes == 2);
    g_display->release(NULL, &g_file);
    EXPECT(g_live == 0);
}

static void test_driver_alone(void) { test_driver(false); }
static void test_driver_over_boot(void) { test_driver(true); }

int main(void)
{
    static const struct host_test tests[] = {
        { "console", test_console }, { "boot", test_boot }, { "driver", test_driver_alone }, { "driver-over-boot", test_driver_over_boot },
        { "input", test_input }, { "panic", test_panic },
    };
    void input_dev_init(void);
    harness_klog_min = 99;
    input_dev_init();
    int rc = harness_run(tests, sizeof(tests) / sizeof(tests[0]));
    boot_screen(0, 0, 0);
    return rc;
}
