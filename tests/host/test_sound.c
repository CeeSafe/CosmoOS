/*
 * test_sound.c - Sound, from a program's write to what the card plays: /dev/dsp (kernel-services/audio/dsp.cee) and the
 * Intel HD Audio driver (drivers/audio/hda.cee) whole, against a simulated controller and simulated codecs. QEMU has a
 * model of both, whose codec is one converter and one socket, and the system is booted on it (tests/boot/sound_test.py);
 * here are codecs as real boards have them, and what that model cannot be told to do.
 *
 * host.mk turns the driver's six register accessors' call sites into the sim_* functions below and changes nothing
 * else. The controller and the codecs are written from the specification the driver is written from, and are strict: a
 * stream started in its reset, DMA outside what the driver allocated or a command to a codec that is not there is a
 * failure (`sim_bad`). A codec is a graph: a sample is heard at a socket only when every widget on some way to a
 * converter of the stream is powered, chosen and not mute, so a driver that opened the wrong way is silent.
 *
 * Time passes only where a program waits: the simulated card then plays another step of the ring, and what it plays is
 * the recording that the tests read.
 */

#include "harness.h"

#include <kernel/dma.h>
#include <kernel/errno.h>
#include <kernel/irq.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/mutex.h>
#include <kernel/percpu.h>
#include <kernel/sched.h>
#include <kernel/thread.h>
#include <kernel/timer.h>
#include <kernel/uaccess.h>
#include <kernel/vfs.h>
#include <kernel/wait.h>

#include <drivers/ceesafe_driver.h>
#include <drivers/pci.h>

#include <kernel/dsp_types.h>
#include <uapi/cosmo/syscall.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int hda_module_init(void);
void hda_module_shutdown(void);

/* ---- what the driver holds ---- */

static long g_opened;       /* programs that have not closed the device: their streams' memory stays */
static long g_kmallocs, g_maps, g_dma_live, g_dma_allocs, g_alloc_fail_at;
#define DMA_MAX 8
static struct { uint8_t *va; size_t size; uint64_t dma; } g_dma[DMA_MAX];
static uint64_t g_dma_next;
static bool g_dma_retained, g_no_msi;

void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    g_kmallocs++;
    return calloc(1, size);
}
void kfree(void *p)
{
    g_kmallocs -= p != NULL;
    free(p);
}
void *dma_alloc(struct device *dev, size_t size, dma_addr_t *out, unsigned flags)
{
    (void)flags;
    if (++g_dma_allocs == g_alloc_fail_at)
        return NULL;
    EXPECT(dev->dma_mask != 0);
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va == NULL) {
            g_dma[i].va = aligned_alloc(4096, size);
            memset(g_dma[i].va, 0, size);
            g_dma[i].size = size;
            *out = g_dma[i].dma = g_dma_next;
            g_dma_next += size + 65536;
            g_dma_live++;
            return g_dma[i].va;
        }
    }
    abort();
}
void dma_free(struct device *dev, size_t size, void *va, dma_addr_t dma)
{
    (void)dev;
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va == va) {
            EXPECT(g_dma[i].size == size && g_dma[i].dma == dma);
            free(va);
            g_dma[i].va = NULL;
            g_dma_live--;
            return;
        }
    }
    EXPECT(!"dma_free of what was not allocated");
}
int dma_set_mask(struct device *dev, unsigned bits)
{
    dev->dma_mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
    return 0;
}
void dma_sync_for_device(struct device *dev, dma_addr_t dma, size_t len, enum dma_dir dir)
{
    (void)dev; (void)dma; (void)len; (void)dir;
}
void device_retain_dma(struct device *dev) { (void)dev; g_dma_retained = true; }

/* ---- the codecs ---- */

enum { OUTPUT = 0, INPUT = 1, MIXER = 2, SELECTOR = 3, PIN = 4 };
enum { AMP_IN = 2, AMP_OUT = 4, AMP_OWN = 8, FORMAT_OWN = 16, LIST = 0x100, DIGITAL = 0x200, POWER = 0x400 };

struct widget {
    uint8_t node;
    uint8_t type;
    uint32_t caps;           /* besides the type */
    uint32_t pin;            /* a pin's capabilities */
    uint32_t config;         /* what the board's maker wrote down for it */
    uint32_t pcm;            /* a converter's own rates and widths */
    uint8_t gain_in, gain_out;   /* its own amplifiers' 0 dB */
    uint16_t list[8];        /* the connection list as the codec gives it, ranges and all; 0 ends it */
    /* what the driver set */
    uint8_t power, chosen, control, eapd, stream;
    uint16_t format;
    uint8_t in[16], out;     /* the amplifiers: 0x80 is mute */
};

struct codec {
    uint32_t function;       /* what kind the group is: 1 is audio */
    uint32_t pcm;
    uint8_t gain_in, gain_out;
    bool long_lists;
    uint8_t power;
    struct widget w[16];
};

#define PCM_ALL 0x000205FFu     /* 16 bits, 8 to 96 and 192 kHz */
#define SPEAKER 0x90170110u     /* fixed, a speaker */
#define PHONES 0x03211020u      /* a jack, headphones */
#define NOTHING 0x40000000u     /* not connected */
#define MICROPHONE 0x03A11830u
#define SPDIF 0x0145E150u

/* A codec as desktop and notebook boards have them: two converters, each behind a mixer that also takes what is
 * recorded; two sockets that choose between the mixers, one of them by a selector whose list has a range in it, with
 * parts that only the maker knows; a microphone's socket, a digital output, and one that leads nowhere. */
static const struct codec BOARD = {
    1, PCM_ALL, 0x03, 0x1f, false, 3, {
        { 0x02, OUTPUT, AMP_OUT | POWER, 0, 0, 0, 0, 0, { 0 }, 3, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x03, OUTPUT, AMP_OUT | POWER, 0, 0, 0, 0, 0, { 0 }, 3, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x06, OUTPUT, DIGITAL, 0, 0, 0, 0, 0, { 0 }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x08, INPUT, LIST, 0, 0, 0, 0, 0, { 0x0b }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x0b, MIXER, LIST | AMP_IN, 0, 0, 0, 0, 0, { 0x18 }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x0c, MIXER, LIST | AMP_IN | POWER, 0, 0, 0, 0, 0, { 0x0b, 0x02 }, 3, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x0d, MIXER, LIST | AMP_IN | POWER, 0, 0, 0, 0, 0, { 0x0b, 0x03 }, 3, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x0f, SELECTOR, LIST | AMP_IN | AMP_OUT | AMP_OWN, 0, 0, 0, 0x05, 0x2a, { 0x06, 0x09, 0x8b, 0x0d }, 0, 0, 0, 0, 0,
          0, { 0 }, 0 },
        { 0x14, PIN, LIST | AMP_OUT | POWER, 0x00010014, SPEAKER, 0, 0, 0, { 0x0c, 0x8d }, 3, 1, 0, 0, 0, 0, { 0 }, 0 },
        { 0x15, PIN, LIST | AMP_OUT, 0x00000010, NOTHING, 0, 0, 0, { 0x0c }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x18, PIN, 0, 0x00000024, MICROPHONE, 0, 0, 0, { 0 }, 0, 0, 0x20, 0, 0, 0, { 0 }, 0 },
        { 0x1b, PIN, LIST | AMP_OUT | AMP_IN, 0x0000001c, PHONES, 0, 0, 0, { 0x0f }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x1e, PIN, LIST | DIGITAL, 0x00000010, SPDIF, 0, 0, 0, { 0x06 }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0 }, { 0 }, { 0 },
    },
};

/* QEMU's, nearly: one converter, with its own rates, and one socket whose use nobody wrote down. */
static const struct codec PLAIN = {
    1, 0, 0, 0, false, 3, {
        { 0x02, OUTPUT, FORMAT_OWN | AMP_OUT | AMP_OWN, 0, 0, 0x000201FC, 0, 0x4a, { 0 }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x03, PIN, LIST, 0x00000010, NOTHING, 0, 0, 0, { 0x02 }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0 },
    },
};

/* A graphics adapter's: its sound leaves by the monitor's cable. */
static const struct codec MONITOR = {
    1, PCM_ALL, 0, 0, false, 3, {
        { 0x04, OUTPUT, DIGITAL, 0, 0, 0, 0, 0, { 0 }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0x05, PIN, LIST | DIGITAL, 0x00000094, 0x18560010, 0, 0, 0, { 0x04 }, 0, 0, 0, 0, 0, 0, { 0 }, 0 },
        { 0 },
    },
};

static struct sim {
    uint32_t gcap, gctl, intctl, corb_at, rirb_at;
    uint64_t corb, rirb;
    uint32_t corbwp, corbrp, corbctl, corbsize, rirbwp, rirbctl, rirbsts, rirbsize, rintcnt;
    uint32_t corb_len, rirb_len;
    struct { uint32_t ctl, sts, lpib, cbl, lvi, fmt; uint64_t bdl; } out;
    bool present[15];
    struct codec codec[15];
    bool dead;               /* the reset is never answered */
    bool mute_commands;      /* no answer comes */
    bool stuck;              /* the reset cannot be entered */
    bool shy_pointer;        /* CORBRP never shows its reset bit */
    bool stalled;            /* no step ends */
    unsigned resets, starts, commands;
    interrupt_handler_fn handler;
    void *handler_arg;
    bool msi;
    int16_t *heard;          /* left and right, in turn */
    size_t nheard, room;
    uint32_t heard_format;
} S;

static struct pci_device g_pdev;
static struct pci_driver *g_driver;

static void sim_bad(const char *what, uint32_t v)
{
    fprintf(stderr, "hda sim: %s (0x%x)\n", what, v);
    EXPECT(!"the device was misused");
}

static uint8_t *bus(uint64_t dma, size_t len)
{
    for (unsigned i = 0; i < DMA_MAX; i++)
        if (g_dma[i].va != NULL && dma >= g_dma[i].dma && dma + len <= g_dma[i].dma + g_dma[i].size)
            return g_dma[i].va + (dma - g_dma[i].dma);
    sim_bad("DMA outside the driver's memory", (uint32_t)dma);
    abort();
}

static struct widget *widget_of(struct codec *c, unsigned node)
{
    for (unsigned i = 0; i < 16; i++)
        if (node != 0 && c->w[i].node == node)
            return &c->w[i];
    return NULL;
}

static uint32_t codec_parameter(struct codec *c, unsigned node, uint32_t which)
{
    unsigned last = 0, n = 0;
    for (unsigned i = 0; i < 16; i++)
        last = c->w[i].node > last ? c->w[i].node : last;
    if (node == 0)
        return which == 0x04 ? 0x00010001 : 0;
    if (node == 1)
        return which == 0x04 ? 0x00020000 | (last - 1) : which == 0x05 ? c->function : which == 0x0a ? c->pcm :
               which == 0x0d ? 0x80000000u | c->gain_in : which == 0x12 ? 0x80000000u | c->gain_out : 0;
    struct widget *w = widget_of(c, node);
    if (w == NULL)
        return which == 0x09 ? 0x00f00000 : 0;   /* the maker's own, whatever it does */
    while (n < 8 && w->list[n] != 0)
        n++;
    switch (which) {
    case 0x09: return (uint32_t)w->type << 20 | w->caps | 1;
    case 0x0a: return w->pcm;
    case 0x0c: return w->pin;
    case 0x0d: return (w->caps & AMP_OWN) != 0 ? 0x80000000u | w->gain_in : 0;
    case 0x0e: return n | (c->long_lists ? 0x80 : 0);
    case 0x12: return (w->caps & AMP_OWN) != 0 ? 0x80000000u | w->gain_out : 0;
    default: return 0;
    }
}

static uint32_t codec_do(struct codec *c, unsigned node, uint32_t what)
{
    uint32_t verb = what >> 8, v = what & 0xff;
    if (verb == 0xf00)
        return codec_parameter(c, node, v);
    if (node == 1 && verb == 0x705)
        c->power = (uint8_t)v;
    struct widget *w = widget_of(c, node);
    if (w == NULL)
        return 0;
    switch (what >> 16) {
    case 0x2:
        w->format = (uint16_t)what;
        return 0;
    case 0x3: {
        uint32_t index = what >> 8 & 15;
        if ((what & 0x3000) != 0x3000 || (what & 0xc000) == 0)
            sim_bad("one side's amplifier", what);
        if ((what & 0x8000) != 0)
            w->out = (uint8_t)what;
        if ((what & 0x4000) != 0)
            w->in[index] = (uint8_t)what;
        return 0;
    }
    default:
        break;
    }
    switch (verb) {
    case 0xf02: {
        uint32_t r = 0;
        for (unsigned i = 0; i < (c->long_lists ? 2u : 4u); i++) {
            uint32_t e = v + i < 8 ? w->list[v + i] : 0;
            r |= c->long_lists ? ((e & 0x7f) | (e & 0x80) << 8) << 16 * i : e << 8 * i;
        }
        return r;
    }
    case 0xf1c: return w->config;
    case 0x701: w->chosen = (uint8_t)v; return 0;
    case 0x705: w->power = (uint8_t)v; return 0;
    case 0x706: w->stream = (uint8_t)v; return 0;
    case 0x707: w->control = (uint8_t)v; return 0;
    case 0x70c: w->eapd = (uint8_t)v; return 0;
    default: sim_bad("a command", what); return 0;
    }
}

/* Whether the stream is heard at a widget, by the way that is open. */
static bool sounds(struct codec *c, unsigned node, unsigned depth)
{
    struct widget *w = widget_of(c, node);
    if (w == NULL || depth > 8 || ((w->caps & POWER) != 0 && w->power != 0) || ((w->caps & AMP_OUT) != 0 && w->out > 127))
        return false;
    uint8_t plain = (w->caps & AMP_OWN) != 0 ? w->gain_out : c->gain_out;
    if ((w->caps & AMP_OUT) != 0 && w->out != plain)
        sim_bad("an amplifier not at 0 dB", node << 8 | w->out);
    if (w->type == OUTPUT)
        return w->stream == 0x10 && w->format == S.out.fmt && (w->caps & DIGITAL) == 0;
    if (w->type == PIN && ((w->control & 0x40) == 0 || ((w->pin & 0x10000) != 0 && (w->eapd & 2) == 0)))
        return false;
    unsigned at = 0, before = 0;
    for (unsigned i = 0; i < 8 && w->list[i] != 0; i++) {
        unsigned to = w->list[i] & 0x7f, from = (w->list[i] & 0x80) != 0 ? before + 1 : to;
        for (; from <= to; from++, at++) {
            if (w->type != MIXER && w->chosen != at)
                continue;
            if ((w->caps & AMP_IN) != 0 && w->type != PIN && w->in[at] > 127)
                continue;
            if (sounds(c, from, depth + 1))
                return true;
        }
        before = to;
    }
    return false;
}

static void sim_commands(void)
{
    while ((S.corbctl & 2) != 0 && (S.rirbctl & 2) != 0 && S.corbrp != S.corbwp && (S.rirbsts & 1) == 0) {
        S.corbrp = (S.corbrp + 1) % S.corb_len;
        uint32_t c;
        memcpy(&c, bus(S.corb + S.corbrp * 4, 4), 4);
        unsigned who = c >> 28;
        S.commands++;
        if (who >= 15 || !S.present[who]) {
            sim_bad("a command to no codec", c);
            continue;
        }
        uint32_t answer[2] = { codec_do(&S.codec[who], c >> 20 & 0x7f, c & 0xfffff), who };
        if (S.mute_commands)
            continue;
        S.rirbwp = (S.rirbwp + 1) % S.rirb_len;
        memcpy(bus(S.rirb + S.rirbwp * 8, 8), answer, 8);
        if (S.rintcnt == 1 && (S.rirbctl & 1) != 0)
            S.rirbsts |= 1;
    }
}

/* The card plays `n` bytes of the ring, and says so at the end of a buffer. */
static void sim_play(uint32_t n)
{
    if ((S.out.ctl & 2) == 0)
        return;
    if (S.out.cbl != 65536 || S.out.lvi != 15)
        sim_bad("the stream's list", S.out.cbl);
    S.heard_format = S.out.fmt;
    bool ended = false;
    for (; n > 0; n -= 4) {
        uint32_t entry[4];
        memcpy(entry, bus(S.out.bdl + S.out.lpib / 4096 * 16, 16), 16);
        if (entry[2] != 4096 || entry[3] != 1)
            sim_bad("a buffer of the list", entry[2]);
        const uint8_t *p = bus(((uint64_t)entry[1] << 32 | entry[0]) + S.out.lpib % 4096, 4);
        if (S.nheard + 2 > S.room) {
            S.room = S.room != 0 ? S.room * 2 : 1u << 20;
            S.heard = realloc(S.heard, S.room * sizeof(*S.heard));
        }
        memcpy(S.heard + S.nheard, p, 4);
        S.nheard += 2;
        S.out.lpib += 4;
        ended |= S.out.lpib % 4096 == 0;
        if (S.out.lpib == S.out.cbl)
            S.out.lpib = 0;
    }
    if (ended && (S.out.ctl & 4) != 0) {
        S.out.sts |= 4;
        if (S.msi && (S.intctl & 0x80000010u) == 0x80000010u)
            S.handler(40, NULL, S.handler_arg);
        else
            sim_bad("an interrupt that nobody takes", S.intctl);
        EXPECT((S.out.sts & 4) == 0);
    }
}

#define SD (0x80u + 4 * 0x20)    /* four input streams come before the first output one */

static uint32_t sim_read(uint64_t off, unsigned width)
{
    switch (off << 8 | width) {
    case 0x0010: return S.gcap;
    case 0x0820: return S.gctl;
    case 0x0e10: {
        uint32_t v = 0;
        for (unsigned i = 0; i < 15; i++)
            v |= (S.gctl & 1) != 0 && S.present[i] ? 1u << i : 0;
        return v;
    }
    case 0x2420: return S.out.sts != 0 ? 0x80000010u : 0;
    case 0x4a10: return S.shy_pointer ? S.corbrp & 0xff : S.corbrp;
    case 0x4e08: return S.corbsize;
    case 0x5810: sim_commands(); return S.rirbwp;
    case 0x5e08: return S.rirbsize;
    case (SD + 0x00) << 8 | 0x20: return S.out.ctl | S.out.sts << 24;
    case (SD + 0x04) << 8 | 0x20: return S.out.lpib;
    default: sim_bad("a register read", (uint32_t)(off << 8 | width)); return 0;
    }
}

static void sim_write(uint64_t off, unsigned width, uint32_t v)
{
    static const uint32_t length[3] = { 2, 16, 256 };
    if ((S.gctl & 1) == 0 && off != 0x08 && off != 0x20)
        sim_bad("a register written in the reset", (uint32_t)off);
    switch (off << 8 | width) {
    case 0x0820:
        if ((v & 1) == 0 && !S.stuck) {
            S.gctl = 0;
            S.resets++;
            S.corbctl = S.rirbctl = S.corbwp = S.corbrp = S.rirbwp = S.rirbsts = 0;
            memset(&S.out, 0, sizeof(S.out));
        } else if ((v & 1) != 0 && !S.dead) {
            S.gctl = 1;
        }
        break;
    case 0x2020: S.intctl = v; break;
    case 0x4020: S.corb = (S.corb & ~0xffffffffull) | v; break;
    case 0x4420: S.corb = (S.corb & 0xffffffffull) | (uint64_t)v << 32; break;
    case 0x4810: S.corbwp = v; sim_commands(); break;
    case 0x4a10: S.corbrp = v; break;
    case 0x4c08: S.corbctl = v; sim_commands(); break;
    case 0x4e08: S.corb_len = length[v]; break;
    case 0x5020: S.rirb = (S.rirb & ~0xffffffffull) | v; break;
    case 0x5420: S.rirb = (S.rirb & 0xffffffffull) | (uint64_t)v << 32; break;
    case 0x5810: S.rirbwp = (v & 0x8000) != 0 ? 0 : S.rirbwp; break;
    case 0x5a10: S.rintcnt = v; break;
    case 0x5c08: S.rirbctl = v; break;
    case 0x5d08: S.rirbsts &= ~v; sim_commands(); break;
    case 0x5e08: S.rirb_len = length[v]; break;
    case 0x7020: case 0x7420: break;
    case (SD + 0x00) << 8 | 0x20:
        if ((v & 1) != 0) {
            if ((S.out.ctl & 2) != 0)
                sim_bad("the stream reset while it runs", v);
            memset(&S.out, 0, sizeof(S.out));
        }
        if ((v & 2) != 0 && (S.out.ctl & 2) == 0) {
            if ((v & 1) != 0 || v >> 20 != 1 || S.out.bdl == 0)
                sim_bad("the stream started", v);
            S.starts++;
        }
        S.out.ctl = v & 0xffffff;
        break;
    case (SD + 0x03) << 8 | 0x08: S.out.sts &= ~v; break;
    case (SD + 0x08) << 8 | 0x20: S.out.cbl = v; break;
    case (SD + 0x0c) << 8 | 0x10: S.out.lvi = v; break;
    case (SD + 0x12) << 8 | 0x10: S.out.fmt = v; break;
    case (SD + 0x18) << 8 | 0x20: S.out.bdl = (S.out.bdl & ~0xffffffffull) | v; break;
    case (SD + 0x1c) << 8 | 0x20: S.out.bdl = (S.out.bdl & 0xffffffffull) | (uint64_t)v << 32; break;
    default: sim_bad("a register written", (uint32_t)(off << 8 | width)); break;
    }
}

uint32_t sim_rd8(const void *a, uint64_t off) { (void)a; return sim_read(off, 0x08); }
uint32_t sim_rd16(const void *a, uint64_t off) { (void)a; return sim_read(off, 0x10); }
uint32_t sim_rd32(const void *a, uint64_t off) { (void)a; return sim_read(off, 0x20); }
void sim_wr8(const void *a, uint64_t off, uint32_t v) { (void)a; sim_write(off, 0x08, v); }
void sim_wr16(const void *a, uint64_t off, uint32_t v) { (void)a; sim_write(off, 0x10, v); }
void sim_wr32(const void *a, uint64_t off, uint32_t v) { (void)a; sim_write(off, 0x20, v); }

/* ---- the bus, and the rest of the kernel ---- */

static uint16_t g_cfg[128];
uint16_t pci_cfg_read16(const struct pci_device *p, uint16_t off) { (void)p; return g_cfg[off / 2]; }
void pci_cfg_write16(const struct pci_device *p, uint16_t off, uint16_t v) { (void)p; g_cfg[off / 2] = v; }
uint8_t pci_find_capability(const struct pci_device *p, uint8_t id, uint8_t prev)
{
    (void)p; (void)prev;
    return id == 0x10 ? 0x70 : 0;
}
void pci_enable_device(struct pci_device *p, bool master) { (void)p; EXPECT(master); }
uintptr_t pci_map_bar(struct pci_device *p, unsigned bar)
{
    (void)p;
    EXPECT(bar == 0);
    g_maps++;
    return 0x1000;
}
void device_unmap_mmio(uintptr_t va) { EXPECT(va == 0x1000); g_maps--; }
int pci_msi_enable(struct pci_device *p, interrupt_handler_fn fn, void *arg, const char *name, unsigned cpu)
{
    (void)p; (void)name; (void)cpu;
    if (g_no_msi)
        return -ENODEV;
    S.handler = fn;
    S.handler_arg = arg;
    S.msi = true;
    return 40;
}
void pci_msi_disable(struct pci_device *p) { (void)p; S.msi = false; }
void synchronize_irq(unsigned vector) { EXPECT(vector == 40); }
int pci_register_driver(struct pci_driver *d) { g_driver = d; return 0; }
void pci_unregister_driver(struct pci_driver *d) { EXPECT(d == g_driver); g_driver = NULL; }

void udelay(uint64_t us) { (void)us; }
void thread_sleep_ns(uint64_t ns) { (void)ns; }

static char g_log[4096];
void cosmo_drv_klog(unsigned level, const char *fmt, const char *s, uint64_t value)
{
    (void)level;
    size_t n = strlen(g_log);
    for (; *fmt != '\0' && n + 64 < sizeof(g_log); fmt++) {
        if (fmt[0] == '%' && fmt[1] == 's')
            n += (size_t)snprintf(g_log + n, 64, "%s", s), fmt++;
        else if (fmt[0] == '%' && fmt[1] == 'u')
            n += (size_t)snprintf(g_log + n, 64, "%llu", (unsigned long long)value), fmt++;
        else
            g_log[n++] = *fmt;
    }
    g_log[n] = '\n';
    g_log[n + 1] = '\0';
}
bool cosmo_drv_selftest(void) { return false; }
const char *cosmo_drv_device_name(const struct device *dev) { return dev->name; }
static bool logged(const char *text) { return strstr(g_log, text) != NULL; }

static const struct chrdev_ops *g_ops;
int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    EXPECT(strcmp(path, "/dev/dsp") == 0 && mode == 0666 && priv == NULL);
    g_ops = ops;
    *out = NULL;
    return 0;
}
static bool g_nonblock;
bool file_nonblocking(const struct file *f) { (void)f; return g_nonblock; }
int file_set_nonblock(struct file *f, int on) { (void)f; bool was = g_nonblock; if (on >= 0) g_nonblock = on != 0; return was; }

static struct thread g_thread;
static struct percpu g_cpu = { .current = &g_thread };
struct percpu *arch_percpu_get(void) { return &g_cpu; }
static bool g_preparing;     /* dsp.cee's one mutex */
void mutex_lock(struct mutex *m) { (void)m; EXPECT(!g_preparing && harness_locks_held() == 0); g_preparing = true; }
void mutex_unlock(struct mutex *m) { (void)m; EXPECT(g_preparing); g_preparing = false; }
void waitqueue_init(struct waitqueue *wq, const char *name) { (void)wq; (void)name; }
unsigned waitqueue_wake_all(struct waitqueue *wq) { (void)wq; EXPECT(harness_locks_held() == 0); return 0; }

static bool g_kill;          /* the program is ended the next time it waits */
static void (*g_waiting)(void);   /* what happens while it waits, once */
int wait_floor_until_killable(struct waitqueue *wq, bool (*cond)(void *), void *arg)
{
    (void)wq;
    EXPECT(harness_locks_held() == 0);
    for (unsigned i = 0; !cond(arg); i++) {
        if (g_waiting != NULL) {
            void (*fn)(void) = g_waiting;
            g_waiting = NULL;
            fn();
            continue;
        }
        if (g_kill)
            return -EINTR;
        if (i > 100) {
            EXPECT(!"a wait that nothing ends");
            return -EINTR;
        }
        sim_play(4096);
    }
    return 0;
}
int copy_from_user(void *dst, uint64_t src, size_t len)
{
    if (src < 4096)
        return -EFAULT;
    memcpy(dst, (const void *)(uintptr_t)src, len);
    return 0;
}
int copy_to_user(uint64_t dst, const void *src, size_t len)
{
    if (dst < 4096)
        return -EFAULT;
    memcpy((void *)(uintptr_t)dst, src, len);
    return 0;
}

/* ---- a test's machine ---- */

static struct file g_file;

static void machine(void)
{
    int16_t *heard = S.heard;
    size_t room = S.room;
    memset(&S, 0, sizeof(S));
    S.heard = heard;
    S.room = room;
    S.gcap = 0x4401;         /* 4 output streams, 4 input, 64-bit addresses */
    S.corbsize = S.rirbsize = 0x72;
    memset(&g_pdev, 0, sizeof(g_pdev));
    snprintf(g_pdev.dev.name, sizeof(g_pdev.dev.name), "pci:00:1b.0");
    g_pdev.vendor = 0x8086;
    memset(g_cfg, 0xff, sizeof(g_cfg));
    g_dma_next = 0x7FFF00000000ull;
    g_dma_allocs = g_alloc_fail_at = 0;
    g_dma_retained = g_no_msi = g_nonblock = g_kill = false;
    g_waiting = NULL;
    g_log[0] = '\0';
    EXPECT(hda_module_init() == 0);
}

static void plug(unsigned at, const struct codec *c)
{
    S.present[at] = true;
    S.codec[at] = *c;
    for (unsigned i = 0; i < 16; i++) {
        memset(S.codec[at].w[i].in, 0x80, sizeof(S.codec[at].w[i].in));
        S.codec[at].w[i].out = 0x80;
    }
}

static int probe(void) { return g_driver->probe(&g_pdev, g_driver->ids); }

static void nothing_held(void)
{
    EXPECT(g_kmallocs == g_opened && g_maps == 0 && !S.msi);
    EXPECT(g_dma_live == (g_dma_retained ? 2 : 0));
    EXPECT(harness_locks_held() == 0);
    for (unsigned i = 0; g_dma_retained && i < DMA_MAX; i++) {
        free(g_dma[i].va);
        g_dma_live -= g_dma[i].va != NULL;
        g_dma[i].va = NULL;
    }
}

static void unplug(void)
{
    g_driver->remove(&g_pdev);
    EXPECT((S.gctl & 1) == 0 || S.stuck);
    nothing_held();
    hda_module_shutdown();
}

static void play_out(void)
{
    for (unsigned i = 0; i < 64 && (S.out.ctl & 2) != 0; i++)
        sim_play(4096);
    EXPECT((S.out.ctl & 2) == 0);
}

static int open_it(void) { return g_ops->open(NULL, &g_file); }
static void close_it(void) { g_ops->release(NULL, &g_file); }
static int64_t put(const void *p, size_t n) { return g_ops->write_file(NULL, &g_file, 0, p, n); }
static int ask(unsigned req, int v)
{
    int64_t rc = g_ops->ioctl(NULL, &g_file, req, (uint64_t)(uintptr_t)&v);
    return rc < 0 ? (int)rc : v;
}
enum { RESET = 0x5000, SYNC = 0x5001, NONBLOCK_ = 0x500e };
#define SPEED 0xc0045002u
#define CHANNELS 0xc0045006u
#define SETFMT 0xc0045005u
#define GETOSPACE 0x8010500cu
#define GETODELAY 0x80045017u
#define SETTRIGGER 0x40045010u

static int16_t g_samples[400000];
static void fill(size_t n)
{
    for (size_t i = 0; i < n; i++)
        g_samples[i] = (int16_t)(i * 7919 % 60000 - 30000 + 1);
}

/* ---- the tests ---- */

/* Every socket worth it plays, by the ways the codec's map shows, and only those. */
static void test_board(void)
{
    machine();
    plug(2, &BOARD);
    EXPECT(probe() == 0);
    EXPECT(logged("hda: pci:00:1b.0: /dev/dsp plays here, on 2 converter(s)"));
    EXPECT((g_cfg[0x44 / 2] & 7) == 0 && (g_cfg[0x78 / 2] & 0x0800) == 0);
    fill(8192);
    EXPECT(open_it() == 0);
    EXPECT(put(g_samples, 16384) == 16384);
    struct codec *c = &S.codec[2];
    EXPECT(c->power == 0);
    EXPECT(sounds(c, 0x14, 0) && sounds(c, 0x1b, 0));
    EXPECT(widget_of(c, 0x14)->control == 0x40 && widget_of(c, 0x1b)->control == 0xc0);   /* headphones driven as such */
    EXPECT(widget_of(c, 0x14)->eapd == 2 && widget_of(c, 0x0f)->chosen == 4);
    EXPECT(widget_of(c, 0x0c)->in[0] == 0x80 && widget_of(c, 0x0c)->in[1] == 3);          /* not what is recorded */
    EXPECT(widget_of(c, 0x0f)->in[4] == 5);
    EXPECT(widget_of(c, 0x15)->control == 0 && widget_of(c, 0x18)->control == 0x20 && widget_of(c, 0x1e)->control == 0);
    EXPECT(widget_of(c, 0x06)->stream == 0);
    play_out();
    EXPECT(S.nheard >= 8192 && memcmp(S.heard, g_samples, 16384) == 0);
    close_it();
    unplug();
}

/* The other forms: lists of long entries, small command rings, a pointer that never shows its reset, 32-bit addresses,
 * a codec whose board says nothing of its socket, and two codecs at once. */
static void test_codecs(void)
{
    machine();
    plug(0, &BOARD);
    S.codec[0].long_lists = true;
    S.corbsize = 0x20;
    S.rirbsize = 0x10;
    S.shy_pointer = true;
    EXPECT(probe() == 0);
    EXPECT(open_it() == 0 && put(g_samples, 4096) == 4096);
    EXPECT(S.corb_len == 16 && S.rirb_len == 2);
    EXPECT(sounds(&S.codec[0], 0x14, 0) && sounds(&S.codec[0], 0x1b, 0));
    close_it();
    unplug();

    machine();
    S.gcap = 0x4400;
    g_dma_next = 0x10000000;
    plug(0, &PLAIN);
    EXPECT(probe() == 0 && g_pdev.dev.dma_mask == 0xffffffffull);
    EXPECT(logged("on 1 converter(s)"));
    EXPECT(open_it() == 0 && put(g_samples, 4096) == 4096);
    EXPECT(sounds(&S.codec[0], 0x03, 0));
    close_it();
    unplug();

    machine();
    plug(0, &BOARD);
    plug(3, &MONITOR);
    plug(14, &PLAIN);
    EXPECT(probe() == 0);
    EXPECT(open_it() == 0 && ask(SPEED, 192000) == 192000 && put(g_samples, 4096) == 4096);
    EXPECT(sounds(&S.codec[0], 0x14, 0) && sounds(&S.codec[14], 0x03, 0) && !sounds(&S.codec[3], 0x05, 0));
    EXPECT(S.out.fmt == 0x0011);     /* 192000 Hz, which one of them has not, goes at 48000 */
    close_it();
    unplug();
}

/* What is no use, and what fails on the way, leaves nothing behind. */
static void test_refused(void)
{
    static const struct { const char *line; int rc; } want[] = {
        { "no codec", -ENODEV }, { "no analogue output", -ENODEV }, { "does not answer after its reset", -EIO },
        { "no analogue output", -ENODEV }, { "no MSI", -ENODEV }, { "no output stream", -ENODEV },
        { "cannot allocate", -ENOMEM }, { "cannot allocate", -ENOMEM }, { "no command ring", -EIO },
        { "no analogue output", -ENODEV },
    };
    for (unsigned i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        machine();
        if (i != 0)
            plug(0, i == 1 ? &MONITOR : &BOARD);
        S.dead = i == 2;
        S.mute_commands = i == 3;
        g_no_msi = i == 4;
        S.gcap = i == 5 ? 0x0401 : S.gcap;
        g_alloc_fail_at = i == 6 ? 1 : i == 7 ? 2 : 0;
        S.corbsize = i == 8 ? 0 : S.corbsize;
        if (i == 9)
            S.codec[0].function = 2;     /* a modem */
        EXPECT(probe() == want[i].rc);
        EXPECT(logged(want[i].line));
        nothing_held();
        EXPECT(open_it() == -ENODEV);
        hda_module_shutdown();
    }

    /* A second card waits, and the first goes on. */
    machine();
    plug(0, &PLAIN);
    EXPECT(probe() == 0);
    struct sim first = S;
    struct pci_device other = g_pdev;
    EXPECT(g_driver->probe(&other, g_driver->ids) == 0 && logged("ready, with 1 converter(s); /dev/dsp plays on another card"));
    struct sim second = S;
    S = first;
    dsp_unregister(&other);          /* it was not the one used */
    EXPECT(open_it() == 0 && put(g_samples, 4096) == 4096);
    close_it();
    S = second;
    g_driver->remove(&other);
    S = first;
    unplug();

    /* One that does not stop keeps its memory. */
    machine();
    plug(0, &PLAIN);
    EXPECT(probe() == 0);
    S.stuck = true;
    g_driver->remove(&g_pdev);
    EXPECT(g_dma_retained && logged("does not stop"));
    nothing_held();
    hda_module_shutdown();
}

/* Ten rings' worth in writes of every size comes out whole and in order; then silence, and the card stops. */
static void test_long(void)
{
    machine();
    plug(0, &PLAIN);
    EXPECT(probe() == 0 && open_it() == 0);
    fill(327680);
    size_t done = 0, total = 327680 * 2;
    for (unsigned i = 0; done < total; i++) {
        size_t n = 1 + i * 2237 % 9001;
        n = n > total - done ? total - done : n;
        EXPECT(put((const char *)g_samples + done, n) == (int64_t)n);
        done += n;
    }
    close_it();
    EXPECT((S.out.ctl & 2) != 0);        /* what was written plays on */
    play_out();
    EXPECT(S.starts == 1 && S.nheard >= 327680 && S.nheard < 327680 + 4096);
    EXPECT(memcmp(S.heard, g_samples, total) == 0);
    for (size_t i = 327680; i < S.nheard; i++)
        EXPECT(S.heard[i] == 0);

    /* Again, from the ring's beginning, with nothing old in it. */
    S.nheard = 0;
    EXPECT(open_it() == 0 && put(g_samples, 400) == 400);
    play_out();
    EXPECT(S.starts == 2 && memcmp(S.heard, g_samples, 400) == 0 && S.heard[200] == 0 && S.nheard == 2048);
    close_it();
    unplug();
}

/* The forms a program may write in, each as the card's. */
static void test_forms(void)
{
    static const uint8_t bytes[] = { 0, 128, 255, 129 };
    machine();
    plug(0, &PLAIN);
    EXPECT(probe() == 0 && open_it() == 0);
    EXPECT(ask(SETFMT, 8) == 8 && ask(SETFMT, 0) == 8 && ask(CHANNELS, 1) == 1);
    EXPECT(put(bytes, 4) == 4);
    play_out();
    static const int16_t mono[] = { -32768, -32768, 0, 0, 32512, 32512, 256, 256, 0 };
    EXPECT(memcmp(S.heard, mono, sizeof(mono)) == 0);
    S.nheard = 0;
    EXPECT(ask(CHANNELS, 2) == 2 && put(bytes, 3) == 3 && put(bytes + 3, 1) == 1);   /* a frame in two writes */
    play_out();
    static const int16_t two[] = { -32768, 0, 32512, 256, 0 };
    EXPECT(memcmp(S.heard, two, sizeof(two)) == 0);

    /* 11025 Hz, which the card has not, at 48000: as long, on straight lines between what was written. */
    S.nheard = 0;
    EXPECT(ask(SETFMT, 16) == 16 && ask(CHANNELS, 1) == 1 && ask(SPEED, 11025) == 11025);
    for (int i = 0; i < 11025; i++)
        g_samples[i] = (int16_t)(i * 2);
    EXPECT(put(g_samples, 22050) == 22050);
    play_out();
    EXPECT(S.heard_format == 0x0011);
    size_t end = S.nheard;
    while (end > 0 && S.heard[end - 1] == 0)
        end--;
    EXPECT(end / 2 >= 47990 && end / 2 <= 48000);
    for (size_t i = 10; i < end / 2; i++) {
        int want = (int)((double)i * 11025 / 48000 * 2) - 2;
        EXPECT(abs(S.heard[2 * i] - want) <= 1 && S.heard[2 * i] == S.heard[2 * i + 1]);
    }

    /* A rate it has is the card's own; the change waits until what came before has been played. */
    EXPECT(put(g_samples, 2000) == 2000);
    EXPECT(ask(SPEED, 44100) == 44100 && (S.out.ctl & 2) != 0);
    EXPECT(put(g_samples, 2000) == 2000 && S.out.fmt == 0x4011);
    play_out();
    close_it();
    unplug();
}

static size_t wav(uint8_t *to, unsigned rate, unsigned channels, unsigned bits, unsigned tag, uint32_t size)
{
    static const uint8_t note[] = "LIST\x05\0\0\0notes";
    uint8_t h[40] = "RIFF____WAVEfmt \x10\0\0\0";
    h[20] = (uint8_t)tag, h[21] = (uint8_t)(tag >> 8), h[22] = (uint8_t)channels;
    for (int i = 0; i < 4; i++)
        h[24 + i] = (uint8_t)(rate >> 8 * i);
    h[34] = (uint8_t)bits;
    memcpy(to, h, 36);
    memcpy(to + 36, note, 14);       /* an odd length, and the byte that evens it */
    memcpy(to + 50, "data", 4);
    memcpy(to + 54, &size, 4);
    return 58;
}

/* A WAV file as it stands: its header is obeyed and not played, nor is what follows its samples. */
static void test_wav(void)
{
    static uint8_t file[4096];
    machine();
    plug(0, &PLAIN);
    EXPECT(probe() == 0 && open_it() == 0);
    size_t at = wav(file, 16000, 1, 16, 1, 1000);
    fill(700);
    memcpy(file + at, g_samples, 1400);
    EXPECT(put(file, 0) == 0);       /* no write at all: the header is still to come */
    EXPECT(put(file, at + 600) == (int64_t)at + 600 && put(file + at + 600, 800) == 800);
    EXPECT(S.out.fmt == 0x0211);
    play_out();
    for (unsigned i = 0; i < 500; i++)
        EXPECT(S.heard[2 * i] == g_samples[i] && S.heard[2 * i + 1] == g_samples[i]);
    EXPECT(S.heard[1000] == 0 && S.heard[1001] == 0);
    close_it();

    /* No length: a program that wrote to a pipe. */
    S.nheard = 0;
    EXPECT(open_it() == 0);
    at = wav(file, 48000, 2, 16, 1, 0);
    memcpy(file + at, g_samples, 1400);
    EXPECT(put(file, at + 1400) == (int64_t)at + 1400);
    play_out();
    EXPECT(memcmp(S.heard, g_samples, 1400) == 0);
    /* Once something was written, a header is samples like any other. */
    EXPECT(put(file, 58) == 58 && ask(GETODELAY, 0) == 56);
    close_it();
    play_out();

    /* The longer form of the same, whose kind of samples is said further on. */
    uint8_t longer[70] = "RIFF____WAVEfmt \x28\0\0\0\xfe\xff\2\0\x80\xbb\0\0____\4\0\x10\0\x16\0\x10\0\3\0\0\0\1\0";
    memcpy(longer + 60, "data\4\0\0\0", 8);
    for (unsigned kind = 1; kind <= 3; kind += 2) {
        longer[44] = (uint8_t)kind;
        EXPECT(open_it() == 0 && put(longer, 70) == (kind == 1 ? 70 : -EINVAL));
        close_it();
        play_out();
    }
    memcpy(longer + 12, "data\4\0\0\0", 8);     /* samples of no known kind */
    EXPECT(open_it() == 0 && put(longer, 24) == -EINVAL);
    close_it();

    static const struct { unsigned rate, channels, bits, tag; size_t cut; } bad[] = {
        { 48000, 6, 16, 1, 100 }, { 48000, 2, 24, 1, 100 }, { 48000, 2, 16, 3, 100 }, { 500, 2, 16, 1, 100 },
        { 48000, 2, 16, 1, 57 }, { 48000, 2, 16, 1, 40 }, { 48000, 2, 16, 1, 12 }, { 0x80000000u, 2, 16, 1, 100 },
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        EXPECT(open_it() == 0);
        wav(file, bad[i].rate, bad[i].channels, bad[i].bits, bad[i].tag, 1000);
        EXPECT(put(file, bad[i].cut) == -EINVAL);
        close_it();
    }
    unplug();
}

static void reset_it(void) { EXPECT(g_ops->ioctl(NULL, &g_file, RESET, 0) == 0); }
static void pull_it(void) { g_driver->remove(&g_pdev); }

/* Waiting, not waiting, being ended, and the card that goes meanwhile. */
static void test_waits(void)
{
    machine();
    plug(0, &PLAIN);
    EXPECT(probe() == 0 && open_it() == 0);
    fill(65536);
    EXPECT(g_ops->ready(NULL, &g_file) == COSMO_IO_WRITABLE);
    EXPECT(ask(NONBLOCK_, 0) == 0 && g_nonblock);
    int64_t n = put(g_samples, 131072);
    EXPECT(n > 60000 && n < 65536 - 4096 + 4 && put(g_samples, 4) == -EAGAIN && g_ops->ready(NULL, &g_file) == 0);
    int info[4];
    EXPECT(g_ops->ioctl(NULL, &g_file, GETOSPACE, (uint64_t)(uintptr_t)info) == 0);
    EXPECT(info[0] == 0 && info[1] == 15 && info[2] == 4096 && info[3] < 4096);
    EXPECT(ask(GETODELAY, 0) == n);
    sim_play(4096);
    EXPECT(g_ops->ready(NULL, &g_file) == COSMO_IO_WRITABLE && ask(GETODELAY, 0) == n - 4096);
    EXPECT(ask(SPEED, 44100) == 44100 && put(g_samples, 4) == -EAGAIN);   /* it still plays at the other rate */
    EXPECT(ask(SPEED, 48000) == 48000);
    EXPECT(g_ops->set_nonblock(NULL, &g_file, 0) == 1);

    g_kill = true;                   /* ended while it waits: what was taken is said, or that it was ended */
    n = put(g_samples, 131072);
    EXPECT(n > 0 && n < 131072 && put(g_samples, 4096) == -EINTR);
    EXPECT(g_ops->ioctl(NULL, &g_file, SYNC, 0) == -EINTR);
    g_kill = false;
    EXPECT(g_ops->ioctl(NULL, &g_file, SYNC, 0) == 0 && ask(GETODELAY, 0) == 0);

    EXPECT(put(g_samples, 60000) == 60000);
    size_t before = S.nheard;
    reset_it();
    EXPECT((S.out.ctl & 2) == 0 && ask(GETODELAY, 0) == 0);
    EXPECT(put(g_samples, 40) == 40);
    play_out();
    EXPECT(memcmp(S.heard + before, g_samples, 40) == 0 && S.heard[before + 20] == 0);
    g_waiting = reset_it;            /* by another thread of the program */
    EXPECT(put(g_samples, 131072) == 131072);

    char byte = 0;
    EXPECT(g_ops->read_file(NULL, &g_file, 0, &byte, 1) == -EINVAL);
    EXPECT(g_ops->ioctl(NULL, &g_file, SPEED, 8) == -EFAULT && ask(0x5401, 0) == -ENOTTY);
    EXPECT(g_ops->ioctl(NULL, &g_file, SETTRIGGER, 8) == -EFAULT && ask(SETTRIGGER, 1) == 1);

    play_out();
    g_waiting = pull_it;
    n = put(g_samples, 131072);
    EXPECT(n > 0 && n < 131072 && put(g_samples, 4) == -ENODEV);
    EXPECT(g_ops->ready(NULL, &g_file) == (COSMO_IO_WRITABLE | COSMO_IO_ERROR));
    EXPECT(g_ops->ioctl(NULL, &g_file, SYNC, 0) == 0 && ask(GETODELAY, 0) == 0);
    EXPECT(g_ops->ioctl(NULL, &g_file, GETOSPACE, (uint64_t)(uintptr_t)info) == 0 && info[3] == 0);
    close_it();
    nothing_held();
    EXPECT(open_it() == -ENODEV);

    /* And the same card back, for a program that never closed it. */
    EXPECT(probe() == 0 && open_it() == 0 && put(g_samples, 400) == 400);
    g_opened = 1;
    unplug();
    g_opened = 0;
    machine();
    plug(0, &PLAIN);
    EXPECT(probe() == 0 && put(g_samples, 400) == 400 && S.starts == 1);
    close_it();
    unplug();
}

/* Two programs and more: what is heard is the sum, each from where it began to its end, and never past the loudest. */
static int64_t write_as(struct file *f, const void *p, size_t n) { return g_ops->write_file(NULL, f, 0, p, n); }
static int number_as(struct file *f, int req, int v) { return g_ops->ioctl(NULL, f, (unsigned)req, (uint64_t)(uintptr_t)&v) == 0 ? v : -1; }
static int clip(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

static void test_together(void)
{
    static struct file f[9];
    static int16_t other[2 * 6000];
    machine();
    plug(0, &PLAIN);
    EXPECT(probe() == 0);
    fill(40000);
    for (size_t i = 0; i < sizeof(other) / 2; i++)
        other[i] = (int16_t)(i * 5801 + 77);
    EXPECT(g_ops->open(NULL, &f[0]) == 0 && g_ops->open(NULL, &f[1]) == 0);
    EXPECT(write_as(&f[0], g_samples, 40000) == 40000);
    sim_play(4000);
    EXPECT(write_as(&f[1], other, 12000) == 12000 && write_as(&f[1], other + 6000, 12000) == 12000);
    EXPECT(number_as(&f[1], GETODELAY, 0) == 24000 && number_as(&f[0], GETODELAY, 0) == 36000);
    EXPECT(g_ops->ready(NULL, &f[1]) == COSMO_IO_WRITABLE);
    sim_play(20000);
    EXPECT(write_as(&f[0], g_samples + 20000, 40000) == 40000);        /* the first goes on without a gap */
    play_out();
    EXPECT(S.starts == 1);
    size_t from = (4000 + 1024) / 2;        /* a quarter of a step after what was played */
    for (size_t i = 0; i < 40000; i++)
        EXPECT(S.heard[i] == clip(g_samples[i] + (i >= from && i < from + 12000 ? other[i - from] : 0)));
    EXPECT(S.heard[40000] == 0);

    /* One is reset and the other is not; one is closed, and plays to its end without its program. */
    S.nheard = 0;
    EXPECT(write_as(&f[0], g_samples, 30000) == 30000 && write_as(&f[1], other, 24000) == 24000);
    sim_play(8000);
    EXPECT(g_ops->ioctl(NULL, &f[0], RESET, 0) == 0 && (S.out.ctl & 2) != 0);
    EXPECT(number_as(&f[0], GETODELAY, 0) == 0 && number_as(&f[1], GETODELAY, 0) > 0);
    g_ops->release(NULL, &f[1]);
    play_out();
    size_t began = 0, cut = (8000 + 1024) / 2;
    for (size_t i = 0; i < 12000 + began; i++)
        EXPECT(S.heard[i] == clip((i < cut ? g_samples[i] : 0) + (i >= 512 && i - 512 < 12000 ? other[i - 512] : 0)));
    EXPECT(S.heard[12512] == 0);

    /* The card keeps its rate while one needs it, and the other's samples are made to fit. */
    EXPECT(number_as(&f[0], SPEED, 44100) == 44100 && write_as(&f[0], g_samples, 4000) == 4000 && S.out.fmt == 0x4011);
    EXPECT(g_ops->open(NULL, &f[1]) == 0);
    static int16_t flat[2 * 4800];
    for (size_t i = 0; i < sizeof(flat) / 2; i++)
        flat[i] = 1000;
    play_out();
    S.nheard = 0;
    EXPECT(write_as(&f[1], flat, 19200) == 19200 && S.out.fmt == 0x4011);
    play_out();
    size_t end = S.nheard;
    while (end > 0 && S.heard[end - 1] == 0)
        end--;
    EXPECT(end / 2 >= 4408 && end / 2 <= 4410);                         /* a tenth of a second at 44100 */
    g_ops->release(NULL, &f[0]);
    EXPECT(write_as(&f[1], flat, 400) == 400 && S.out.fmt == 0x0011);   /* alone, it has its own */
    g_ops->release(NULL, &f[1]);
    play_out();

    /* A stream ends where it ends, whatever its memory held before; another goes on there. */
    for (int i = 0; i < 2; i++)
        EXPECT(g_ops->open(NULL, &f[i]) == 0);
    EXPECT(write_as(&f[0], flat, 19200) == 19200);
    play_out();
    EXPECT(g_ops->ioctl(NULL, &f[0], RESET, 0) == 0);
    S.nheard = 0;
    EXPECT(write_as(&f[0], flat, 4000) == 4000 && write_as(&f[1], flat, 8000) == 8000);
    play_out();
    for (size_t i = 0; i < 512 + 4000; i++)
        EXPECT(S.heard[i] == (i >= 512 && i < 2000 ? 2000 : 1000));

    /* Closed while it plays: its memory and the card's rate are its own until the end. */
    S.nheard = 0;
    EXPECT(write_as(&f[0], g_samples, 40000) == 40000);
    g_ops->release(NULL, &f[0]);
    g_ops->release(NULL, &f[1]);
    EXPECT(g_kmallocs == 1 + 1);        /* the driver's own, and that stream's */
    EXPECT(g_ops->open(NULL, &f[1]) == 0 && number_as(&f[1], SPEED, 44100) == 44100);
    EXPECT(write_as(&f[1], flat, 4) == 4 && S.out.fmt == 0x0011 );
    play_out();
    EXPECT(memcmp(S.heard, g_samples, 1024) == 0 && memcmp(S.heard + 600, g_samples + 600, 40000 - 1200) == 0);
    g_ops->release(NULL, &f[1]);

    /* Eight at once, and no more. */
    for (int i = 0; i < 8; i++)
        EXPECT(g_ops->open(NULL, &f[i]) == 0 && write_as(&f[i], flat, 8000) == 8000);
    EXPECT(g_ops->open(NULL, &f[8]) == -EBUSY);
    g_ops->release(NULL, &f[3]);
    EXPECT(g_ops->open(NULL, &f[8]) == -EBUSY);                         /* it still plays */
    S.nheard = 0;
    play_out();
    EXPECT(S.heard[1600] == 8000);
    EXPECT(g_ops->open(NULL, &f[8]) == 0);
    for (int i = 0; i < 9; i++)
        if (i != 3)
            g_ops->release(NULL, &f[i]);
    EXPECT(g_kmallocs == 0 + 1);        /* the driver's own */
    unplug();
}

/* A codec that stops answering is an error for the program that changes the rate, not a wait. */
static void test_dead_codec(void)
{
    machine();
    plug(0, &PLAIN);
    EXPECT(probe() == 0 && open_it() == 0);
    S.mute_commands = true;
    EXPECT(put(g_samples, 400) == -EIO);
    close_it();
    unplug();
}

/* With no card there is nothing to open. */
static void test_none(void)
{
    dsp_dev_init();
    EXPECT(open_it() == -ENODEV);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "none", test_none },
        { "board", test_board },
        { "codecs", test_codecs },
        { "refused", test_refused },
        { "long", test_long },
        { "forms", test_forms },
        { "wav", test_wav },
        { "waits", test_waits },
        { "together", test_together },
        { "dead-codec", test_dead_codec },
    };
    harness_klog_min = 99;
    int rc = harness_run(tests, sizeof(tests) / sizeof(tests[0]));
    free(S.heard);
    return rc;
}
