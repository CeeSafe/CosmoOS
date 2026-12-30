/*
 * test_iwm.c - The Intel 3160 Wi-Fi driver (drivers/network/iwm.cee) against a
 * simulated chip. QEMU has no model of it, so this is where the driver's
 * power-up, its loading of the firmware, its commands and its scan run without
 * hardware.
 *
 * The whole driver is under test, as the module is built: host.mk turns the
 * three register accessors' call sites into the sim_* functions below and
 * changes nothing else. The chip, and the firmware that runs on it, are
 * written from the description the driver is written from (OpenBSD's if_iwm.c
 * and if_iwmreg.h, whose values are copied here under its names) and are
 * strict: an inner register touched while the chip may sleep, DMA outside what
 * the driver allocated, a section of firmware out of place, a command out of
 * its order or of another size or content than the firmware expects is a
 * failure (`sim_bad`). They lose pieces, answers and interrupts when told to.
 *
 * The firmware file is made here: Intel's is not in the tree. With
 * COSMO_IWM_FIRMWARE=<path to iwlwifi-3160-17.ucode> in the environment the
 * tests run with that file instead, which is how the driver's reading of the
 * real one was checked.
 *
 * Kernel services are stubs that count what the driver holds, so every test
 * ends by checking that nothing is left.
 */

#include "harness.h"

#include <kernel/dma.h>
#include <kernel/errno.h>
#include <kernel/firmware.h>
#include <kernel/irq.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/mutex.h>
#include <kernel/thread.h>
#include <kernel/timer.h>
#include <kernel/wlan.h>

#include <drivers/ceesafe_driver.h>
#include <drivers/pci.h>
#include <drivers/virtio.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int iwm_module_init(void);
void iwm_module_shutdown(void);

/* ---- if_iwmreg.h's values, without their IWM_ ---- */

#define CSR_HW_IF_CONFIG_REG 0x000
#define CSR_INT_COALESCING 0x004
#define CSR_INT 0x008
#define CSR_INT_MASK 0x00c
#define CSR_FH_INT_STATUS 0x010
#define CSR_RESET 0x020
#define CSR_GP_CNTRL 0x024
#define CSR_HW_REV 0x028
#define CSR_UCODE_DRV_GP1_CLR 0x05c
#define CSR_DRAM_INT_TBL_REG 0x0a0
#define HBUS_TARG_MEM_WADDR 0x410
#define HBUS_TARG_MEM_WDAT 0x418
#define HBUS_TARG_PRPH_WADDR 0x444
#define HBUS_TARG_PRPH_RADDR 0x448
#define HBUS_TARG_PRPH_WDAT 0x44c
#define HBUS_TARG_PRPH_RDAT 0x450
#define HBUS_TARG_WRPTR 0x460
#define FH_TFDIB_CTRL0_SRVC 0x1948
#define FH_TFDIB_CTRL1_SRVC 0x194c
#define FH_KW_MEM_ADDR_REG 0x197c
#define FH_SRVC_SRAM_ADDR 0x19c8
#define FH_RSCSR_CHNL0_STTS_WPTR_REG 0x1bc0
#define FH_RSCSR_CHNL0_RBDCB_BASE_REG 0x1bc4
#define FH_RSCSR_CHNL0_WPTR 0x1bc8
#define FH_MEM_RCSR_CHNL0_CONFIG_REG 0x1c00
#define FH_MEM_RSSR_RX_STATUS_REG 0x1c44
#define FH_TCSR_CONFIG(chnl) (0x1d00 + 0x20 * (chnl))
#define FH_TCSR_BUF_STS(chnl) (0x1d00 + 0x20 * (chnl) + 0x8)
#define FH_TSSR_TX_STATUS_REG 0x1eb0

#define HW_IF_NIC_READY 0x00400000u
#define GP_MAC_CLOCK_READY 0x1u
#define GP_INIT_DONE 0x4u
#define GP_MAC_ACCESS_REQ 0x8u
#define GP_HW_RF_KILL_SW 0x08000000u
#define RESET_SW_RESET 0x80u
#define RESET_MASTER_DISABLED 0x100u
#define RESET_STOP_MASTER 0x200u
#define INT_BIT_ALIVE 0x1u
#define INT_BIT_SW_RX 0x8u
#define INT_BIT_RF_KILL 0x80u
#define INT_BIT_SW_ERR 0x02000000u
#define INT_BIT_FH_TX 0x08000000u
#define INT_BIT_RX_PERIODIC 0x10000000u
#define INT_BIT_HW_ERR 0x20000000u
#define INT_BIT_FH_RX 0x80000000u
#define INI_SET_MASK 0xba00008bu
#define FH_INT_TX_MASK 0x3u
#define FH_INT_RX_MASK 0x40030000u

#define SCD_BASE 0xa02c00u
#define SCD_SRAM_BASE_ADDR (SCD_BASE + 0x0)
#define SCD_DRAM_BASE_ADDR (SCD_BASE + 0x8)
#define SCD_TXFACT (SCD_BASE + 0x10)
#define SCD_EN_CTRL 0xa02e54u
#define SCD_QUEUE_STATUS(q) (SCD_BASE + 0x10c + (q) * 4)   /* queues below 20 */
#define LMPM_CHICK 0xa01ff8u
#define APMG_CLK_EN_REG 0x3004u

#define CMD_ALIVE 0x01
#define CMD_REPLY_ERROR 0x02
#define CMD_INIT_COMPLETE_NOTIF 0x04
#define CMD_PHY_CONTEXT 0x08
#define CMD_ADD_STA 0x18
#define CMD_SCD_QUEUE_CFG 0x1d
#define CMD_SCAN_OFFLOAD_REQUEST 0x51
#define CMD_PHY_CONFIGURATION 0x6a
#define CMD_CALIB_RES_NOTIF_PHY_DB 0x6b
#define CMD_PHY_DB 0x6c
#define CMD_POWER_TABLE 0x77
#define CMD_THERMAL_MNG_BACKOFF 0x7e
#define CMD_NVM_ACCESS 0x88
#define CMD_TX_ANT_CONFIGURATION 0x98
#define CMD_BT_CONFIG 0x9b
#define CMD_REPLY_RX_PHY 0xc0
#define CMD_REPLY_RX_MPDU 0xc1
#define CMD_SF_CFG 0xd1
#define CMD_BEACON_FILTERING 0xd2
#define CMD_SCAN_ITERATION_COMPLETE 0xe7
#define CMD_LTR_CONFIG 0xee
#define CMD_DQA_ENABLE 0x0500   /* IWM_WIDE_ID(IWM_DATA_PATH_GROUP, IWM_DQA_ENABLE_CMD) */

#define TLV_UCODE_MAGIC 0x0a4c5749u
#define TLV_PROBE_MAX_LEN 6
#define TLV_FLAGS 18
#define TLV_SEC_RT 19
#define TLV_SEC_INIT 20
#define TLV_DEF_CALIB 22
#define TLV_PHY_SKU 23
#define TLV_NUM_OF_CPU 27
#define TLV_API_CHANGES_SET 29
#define TLV_ENABLED_CAPABILITIES 30
#define TLV_N_SCAN_CHANNELS 31
#define TLV_PAGING 32
#define SEPARATOR 0xffffccccu

/* ---- what the driver holds ---- */

static long g_kmallocs, g_maps, g_firmwares;
static long g_alloc_fail_at;   /* the nth dma_alloc fails (0: none) */
static long g_dma_allocs;
static long g_kmalloc_fail_at, g_kmalloc_count;

#define DMA_MAX 96
static struct { uint8_t *va; size_t size; uint64_t dma; } g_dma[DMA_MAX];
static uint64_t g_dma_next;
static unsigned g_dma_live;

void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    if (g_kmalloc_fail_at != 0 && ++g_kmalloc_count == g_kmalloc_fail_at)
        return NULL;
    g_kmallocs++;
    return calloc(1, size);
}
void kfree(void *p)
{
    if (p != NULL)
        g_kmallocs--;
    free(p);
}
void mutex_init(struct mutex *m, const char *name) { (void)name; m->owner = NULL; }
void mutex_lock(struct mutex *m) { EXPECT(m->owner == NULL); m->owner = (void *)1; }
void mutex_unlock(struct mutex *m) { EXPECT(m->owner != NULL); m->owner = NULL; }

/* Bus addresses are nothing like the pointers, and a gap lies between allocations. */
void *dma_alloc(struct device *dev, size_t size, dma_addr_t *out, unsigned flags)
{
    EXPECT(dev->dma_mask == 0xffffffffu && (flags & DMA_ZERO) != 0 && size % 4096 == 0);
    if (g_alloc_fail_at != 0 && ++g_dma_allocs == g_alloc_fail_at)
        return NULL;
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va == NULL) {
            g_dma[i].va = aligned_alloc(4096, size);
            memset(g_dma[i].va, 0, size);
            g_dma[i].size = size;
            g_dma[i].dma = g_dma_next;
            g_dma_next += size + 65536;
            g_dma_live++;
            *out = g_dma[i].dma;
            return g_dma[i].va;
        }
    }
    abort();
}
/* The CPU's stores to a piece of DMA memory are ordered before the register write that tells the chip of them. The
 * simulated chip takes a doorbell only after one (bell() below); `g_unordered` is the test's own mistake to plant. */
static bool g_ordered;
static unsigned g_orders;
void dma_sync_for_device(struct device *dev, dma_addr_t dma, size_t len, enum dma_dir dir)
{
    (void)dev;
    EXPECT(dir == DMA_BIDIRECTIONAL);
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va != NULL && g_dma[i].dma == dma && g_dma[i].size == len) {
            g_ordered = true;
            g_orders++;
            return;
        }
    }
    EXPECT(!"dma_sync_for_device of what is no allocation of the driver's");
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

/* ---- the firmware file ---- */

static uint8_t *g_file;
static size_t g_file_len;
static int g_file_rc;          /* what firmware_load says when not 0 */
static unsigned g_file_loads;

int32_t firmware_load(const char *name, struct firmware *out)
{
    EXPECT(strcmp(name, "iwm-3160-17") == 0);
    EXPECT(harness_locks_held() == 0);
    g_file_loads++;
    out->data = NULL;
    out->size = 0;
    if (g_file_rc != 0)
        return g_file_rc;
    out->data = malloc(g_file_len);
    memcpy(out->data, g_file, g_file_len);
    out->size = g_file_len;
    g_firmwares++;
    return 0;
}
void firmware_release(struct firmware *fw)
{
    if (fw->data != NULL) {
        memset(fw->data, 0xDD, fw->size);   /* what the driver still reads of it is wrong from here on */
        free(fw->data);
        g_firmwares--;
    }
    fw->data = NULL;
    fw->size = 0;
}

static void w32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void w16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static uint32_t r32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t r16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

/* What the made file is made from; a test changes a field and makes it again. */
static struct file_spec {
    uint32_t magic, flags, api0, capa0, capa1, capa2, phy_sku, scan_channels, probe_max, cpus;
    bool has_flags, paging, no_init, no_regular, cut, second_cpu, old_version;
    uint32_t init_len[2], regular_len[2];
} F;

static uint8_t section_byte(uint32_t program, uint32_t section, uint32_t i)
{
    return (uint8_t)(program * 89 + section * 31 + i * 7 + (i >> 9));
}
static size_t tlv(uint8_t *at, uint32_t type, const void *data, uint32_t len)
{
    w32(at, type);
    w32(at + 4, len);
    if (len != 0)
        memcpy(at + 8, data, len);
    memset(at + 8 + len, 0, (4 - len % 4) % 4);
    return 8 + ((len + 3) & ~3u);
}
static size_t tlv32(uint8_t *at, uint32_t type, uint32_t a) { return tlv(at, type, &a, 4); }
static size_t tlv_pair(uint8_t *at, uint32_t type, uint32_t a, uint32_t b)
{
    uint32_t v[2] = { a, b };
    return tlv(at, type, v, 8);
}
static size_t tlv_section(uint8_t *at, uint32_t type, uint32_t program, uint32_t section, uint32_t addr, uint32_t len)
{
    uint8_t *data = malloc(4 + len);
    w32(data, addr);
    for (uint32_t i = 0; i < len; i++)
        data[4 + i] = section_byte(program, section, i);
    size_t n = tlv(at, type, data, 4 + len);
    free(data);
    return n;
}

/* The sections' addresses: the first in the chip's low memory, the second in its "extended" range. */
static const uint32_t g_section_addr[2] = { 0x00800000, 0x00040000 };

static void file_spec_default(void)
{
    memset(&F, 0, sizeof(F));
    F.magic = TLV_UCODE_MAGIC;
    F.has_flags = true;
    F.flags = 0x58facbff;       /* as Intel's version 17 for the 3160 has them */
    F.api0 = 0x0d9afcfb;
    F.capa0 = 0x00009090;
    F.phy_sku = 0x00110018;
    F.scan_channels = 40;
    F.probe_max = 0x200;
    F.cpus = 1;
    F.init_len[0] = 9000;
    F.init_len[1] = 0x20000 + 5000;   /* two pieces */
    F.regular_len[0] = 12345;
    F.regular_len[1] = 0x20000 + 30001;
}

static void file_make(void)
{
    free(g_file);
    g_file = calloc(1, 1 << 20);
    uint8_t *p = g_file;
    w32(p + 4, F.magic);
    snprintf((char *)p + 8, 64, "a firmware made by test_iwm.c");
    w32(p + 72, F.old_version ? 16u << 24 | 3 << 16 | 2 << 8 : 17);   /* the top byte, or plainly as Intel's 17 has it */
    w32(p + 76, 459231);
    size_t at = 88;
    at += tlv32(p + at, TLV_PROBE_MAX_LEN, F.probe_max);
    if (F.has_flags)
        at += tlv32(p + at, TLV_FLAGS, F.flags);
    at += tlv_pair(p + at, TLV_API_CHANGES_SET, 0, F.api0);
    at += tlv_pair(p + at, TLV_API_CHANGES_SET, 1, 0);
    at += tlv_pair(p + at, TLV_ENABLED_CAPABILITIES, 0, F.capa0);
    at += tlv_pair(p + at, TLV_ENABLED_CAPABILITIES, 1, F.capa1);
    at += tlv_pair(p + at, TLV_ENABLED_CAPABILITIES, 2, F.capa2);
    at += tlv32(p + at, TLV_N_SCAN_CHANNELS, F.scan_channels);
    at += tlv32(p + at, TLV_NUM_OF_CPU, F.cpus);
    at += tlv32(p + at, 999, 0x12345678);   /* a kind the driver does not know: passed over */
    at += tlv(p + at, 998, "odd", 3);       /* and one padded to four bytes */
    if (F.paging)
        at += tlv32(p + at, TLV_PAGING, 0x8000);
    for (uint32_t s = 0; s < 2 && !F.no_regular; s++)
        at += tlv_section(p + at, TLV_SEC_RT, 2, s, g_section_addr[s], F.regular_len[s]);
    if (!F.no_regular)
        at += tlv_section(p + at, TLV_SEC_RT, 2, 2, SEPARATOR, 28);   /* the mark that ends the first processor's */
    if (F.second_cpu)
        at += tlv_section(p + at, TLV_SEC_RT, 2, 3, 0x00405000, 64);  /* what follows it is not for the first */
    for (uint32_t s = 0; s < 2 && !F.no_init; s++)
        at += tlv_section(p + at, TLV_SEC_INIT, 1, s, g_section_addr[s], F.init_len[s]);
    if (!F.no_init)
        at += tlv_section(p + at, TLV_SEC_INIT, 1, 2, SEPARATOR, 28);
    /* Which calibrations each program makes: the regular one's, then the init one's. */
    uint32_t calib[3] = { 0, 0x008c1dfb, 0x1133 };
    at += tlv(p + at, TLV_DEF_CALIB, calib, 12);
    calib[0] = 1;
    calib[2] = 0;
    at += tlv(p + at, TLV_DEF_CALIB, calib, 12);
    at += tlv32(p + at, TLV_PHY_SKU, F.phy_sku);
    g_file_len = F.cut ? at - 7 : at;
}

/* The file as the chip's side reads it, with its own walk: what each program's sections are, up to the mark, and
 * what the firmware expects of its driver. */
static struct file_view {
    struct { uint32_t addr; const uint8_t *data; uint32_t len; } sect[3][8];   /* [1] init, [2] regular */
    unsigned nsect[3];
    uint32_t flags, capa0, phy_sku, scan_channels, calib_flow[3], calib_event[3];
} V;

static void file_view(void)
{
    memset(&V, 0, sizeof(V));
    V.scan_channels = 40;
    bool ended[3] = { false, false, false };
    for (size_t at = 88; at + 8 <= g_file_len;) {
        uint32_t type = r32(g_file + at), len = r32(g_file + at + 4);
        const uint8_t *d = g_file + at + 8;
        if (at + 8 + len > g_file_len)
            break;
        if (type == TLV_SEC_RT || type == TLV_SEC_INIT) {
            unsigned prog = type == TLV_SEC_INIT ? 1 : 2;
            if (r32(d) == SEPARATOR)
                ended[prog] = true;
            else if (!ended[prog] && V.nsect[prog] < 8) {
                V.sect[prog][V.nsect[prog]].addr = r32(d);
                V.sect[prog][V.nsect[prog]].data = d + 4;
                V.sect[prog][V.nsect[prog]++].len = len - 4;
            }
        } else if (type == TLV_FLAGS)
            V.flags = r32(d);
        else if (type == TLV_ENABLED_CAPABILITIES && r32(d) == 0)
            V.capa0 = r32(d + 4);
        else if (type == TLV_PHY_SKU)
            V.phy_sku = r32(d);
        else if (type == TLV_N_SCAN_CHANNELS)
            V.scan_channels = r32(d);
        else if (type == TLV_DEF_CALIB) {
            unsigned prog = r32(d) == 1 ? 1 : 2;   /* IWM_UCODE_TYPE_INIT is 1, REGULAR 0 */
            V.calib_flow[prog] = r32(d + 4);
            V.calib_event[prog] = r32(d + 8);
        }
        at += 8 + ((len + 3) & ~3u);
    }
}

/* ---- the chip ---- */

#define SCHED_BASE 0x00a02800u   /* where the firmware says its scheduler's memory is */
#define OUT_MAX 128
#define LOG_MAX 128

static struct sim {
    /* the hardware */
    uint32_t hw_if, gp, reset_reg, int_mask, int_cause, fh_int;
    uint32_t reg[0x2000 / 4];           /* registers with no behaviour of their own, by offset */
    uint32_t prph_waddr, prph_raddr, mem_waddr;
    struct { uint32_t addr, val; } prph[64];
    unsigned nprph;
    uint32_t sram[0x400];               /* the scheduler's memory: SCHED_BASE .. + 0x1000 */
    bool not_ready;                     /* the chip is held by something else in the machine */
    bool no_clock;                      /* its clock never settles */
    bool radio_off;                     /* the machine's radio switch */
    bool gone;                          /* off the bus: every register reads all ones */
    bool tx_busy;                       /* the transmit DMA channels do not go idle */
    unsigned sw_resets;
    /* its interrupt */
    bool msi_enabled, msi_pending;
    interrupt_handler_fn handler;
    void *handler_arg;
    unsigned msis;
    bool ict;
    uint64_t ict_pa;
    unsigned ict_at;
    /* the firmware on its way and running */
    struct { uint32_t addr, len; unsigned right; } piece[32];   /* right: bit n for program n's bytes */
    unsigned npieces;
    unsigned program;                   /* 0 none, 1 init, 2 regular */
    unsigned lose_piece;                /* the nth piece from now never says it arrived (0: none) */
    bool no_alive;
    uint16_t alive_status;
    unsigned alive_version;             /* 1, 2 or 3: the layout of the firmware's first word */
    unsigned starts[3];                 /* how often each program was started */
    /* what it has to say, and where */
    struct { uint8_t bytes[4096]; uint32_t len; } out[OUT_MAX];
    unsigned nout;
    unsigned rx_at;                     /* the next receive buffer */
    uint16_t closed;
    bool pack;                          /* several packets to a buffer */
    /* commands */
    unsigned cmd_read;                  /* the command ring's place the firmware is at */
    bool kicked;
    unsigned kick_to;
    uint16_t log[LOG_MAX];              /* every command taken since the last program start, in order */
    unsigned nlog;
    unsigned ncommands;                 /* since the test began */
    uint16_t lose_cmd;                  /* this command is never answered (0: none) */
    uint16_t fail_cmd;                  /* this one is answered as failed */
    unsigned fail_after;                /* ... from its nth occurrence on (0: the first) */
    uint16_t mark_cmd;                  /* a command done as asked whose answer is marked as failed all the same */
    uint16_t mute_cmd;                  /* a command done as asked and never answered */
    unsigned fail_seen;
    bool queue_enabled[31];
    bool queue_placed[31];
    uint8_t queue_sta[31], queue_fifo[31];
    bool dqa, aux_sta, power, beacon_filter_off, bt, sf, tx_ant, phy_cfg, backoff, ltr;
    unsigned phy_contexts;
    /* the chip's own memory, and its radio's calibration */
    uint8_t nvm_hw[256], nvm_sw[512];
    uint16_t nvm_status;
    uint16_t nvm_short;                 /* a section this many bytes long (0: whole) */
    bool no_calib, no_init_complete, huge_calib;
    struct { uint16_t type, group, len; uint8_t data[600]; } calib[20];
    unsigned ncalib, calib_got;
    /* a scan */
    bool scanning;
    unsigned scans;
    uint8_t scan_req[2048];
    uint32_t scan_len;
} S;

static unsigned g_bad;
static void sim_bad(const char *what, uint32_t v)
{
    fprintf(stderr, "iwm sim: %s (0x%x)\n", what, v);
    g_bad++;
    EXPECT(!"the chip was misused");
}

/* The host's address of `len` bytes at bus address `dma`; NULL (and a failure) outside what was allocated. */
static uint8_t *bus(uint64_t dma, size_t len)
{
    for (unsigned i = 0; i < DMA_MAX; i++)
        if (g_dma[i].va != NULL && dma >= g_dma[i].dma && dma + len <= g_dma[i].dma + g_dma[i].size)
            return g_dma[i].va + (dma - g_dma[i].dma);
    sim_bad("DMA outside the driver's memory", (uint32_t)dma);
    return NULL;
}

static bool awake(void) { return (S.gp & (GP_INIT_DONE | GP_MAC_ACCESS_REQ)) == (GP_INIT_DONE | GP_MAC_ACCESS_REQ); }

static uint32_t *prph(uint32_t addr)
{
    addr &= 0x000fffff;   /* what of an address goes over the bus */
    for (unsigned i = 0; i < S.nprph; i++)
        if (S.prph[i].addr == addr)
            return &S.prph[i].val;
    if (S.nprph == 64) {
        sim_bad("too many inner registers", addr);
        return &S.prph[0].val;
    }
    S.prph[S.nprph].addr = addr;
    S.prph[S.nprph].val = addr == (SCD_SRAM_BASE_ADDR & 0x000fffff) ? SCHED_BASE : 0;
    return &S.prph[S.nprph++].val;
}

/* A cause to interrupt for: into the table in memory once the firmware has one, and an MSI when it is not masked. */
static void cause(uint32_t bits)
{
    S.int_cause |= bits;
    if (S.ict) {
        uint8_t *t = bus(S.ict_pa, 4096);
        if (t != NULL) {
            /* The table's word holds the register's low byte, and its high byte one place up. */
            w32(t + S.ict_at * 4, (bits & 0xff) | (bits >> 24) << 8);
            S.ict_at = (S.ict_at + 1) % 1024;
        }
    }
    if ((S.int_cause & S.int_mask) != 0 && S.msi_enabled)
        S.msi_pending = true;
}

/* A software reset: the chip's processor stops, and everything it was told is forgotten. */
static void sw_reset(void)
{
    S.gp = 0;
    S.int_mask = 0;
    S.int_cause = S.fh_int = 0;
    S.ict = false;
    S.npieces = 0;
    S.program = 0;
    S.nout = 0;
    S.kicked = false;
    S.cmd_read = 0;
    S.scanning = false;
    S.nprph = 0;
    memset(S.reg, 0, sizeof(S.reg));
    memset(S.sram, 0, sizeof(S.sram));
    memset(S.queue_enabled, 0, sizeof(S.queue_enabled));
    memset(S.queue_placed, 0, sizeof(S.queue_placed));
    S.dqa = S.aux_sta = S.power = S.beacon_filter_off = S.bt = S.sf = S.tx_ant = S.phy_cfg = S.backoff = S.ltr = false;
    S.phy_contexts = 0;
    S.calib_got = 0;
    S.sw_resets++;
}

/* A packet for the driver: its first word, its header (`qid` with bit 7 for what the firmware says of itself) and
 * `len` bytes of payload. */
static uint8_t *say(uint16_t code, uint8_t qid, uint8_t idx, uint32_t len)
{
    if (S.nout == OUT_MAX || len + 8 > 4096) {
        sim_bad("too much to say", code);
        S.nout = 0;
    }
    uint8_t *p = S.out[S.nout].bytes;
    memset(p, 0, 8 + len);
    w32(p, 4 + len);
    p[4] = (uint8_t)code;
    p[5] = (uint8_t)(code >> 8);
    p[6] = idx;
    p[7] = qid;
    if (qid == 0 && code == S.mark_cmd && code != 0)
        p[5] |= 0x40;   /* IWM_CMD_FAILED_MSK */
    S.out[S.nout++].len = 8 + len;
    if (qid == 0 && code == S.mute_cmd && code != 0)
        S.nout--;       /* written, and not said */
    return p + 8;
}

/* What the firmware has to say goes into the receive buffers, and the chip interrupts. */
static void deliver(void)
{
    if (S.nout == 0)
        return;
    if ((S.reg[FH_MEM_RCSR_CHNL0_CONFIG_REG / 4] & 0x80000000u) == 0) {
        sim_bad("the firmware speaks and the receive channel is off", 0);
        S.nout = 0;
        return;
    }
    uint64_t ring = (uint64_t)S.reg[FH_RSCSR_CHNL0_RBDCB_BASE_REG / 4] << 8;
    uint64_t status = (uint64_t)S.reg[FH_RSCSR_CHNL0_STTS_WPTR_REG / 4] << 4;
    unsigned n = 0;
    while (n < S.nout) {
        /* The driver gave back every buffer up to its write pointer; the chip may not pass it. */
        if (((S.rx_at + 1) & 255) == (S.reg[FH_RSCSR_CHNL0_WPTR / 4] & 255))
            break;
        uint8_t *d = bus(ring + S.rx_at * 4, 4);
        if (d == NULL)
            break;
        uint8_t *buf = bus((uint64_t)r32(d) << 8, 4096);
        if (buf == NULL)
            break;
        memset(buf, 0, 4096);
        uint32_t at = 0;
        do {
            memcpy(buf + at, S.out[n].bytes, S.out[n].len);
            at += (S.out[n].len + 0x3f) & ~0x3fu;   /* each packet starts on a multiple of 64 bytes */
            n++;
        } while (S.pack && n < S.nout && at + S.out[n].len <= 4096);
        if (at + 8 <= 4096)
            w32(buf + at, 0x55550000);              /* IWM_FH_RSCSR_FRAME_INVALID: no packet after the last */
        S.rx_at = (S.rx_at + 1) & 255;
        S.closed = (uint16_t)((S.closed + 1) & 0xfff);
    }
    memmove(&S.out[0], &S.out[n], (S.nout - n) * sizeof(S.out[0]));
    S.nout -= n;
    uint8_t *st = bus(status, 16);
    if (st != NULL)
        w16(st, S.closed);
    S.fh_int |= 0x00010000;
    cause(INT_BIT_FH_RX);
}

/* The chip's processor leaves reset: it runs what was loaded, if that is one of the file's programs whole. */
static void cpu_start(void)
{
    for (unsigned prog = 1; prog <= 2 && S.program == 0; prog++) {
        unsigned want = 0;
        bool same = true;
        for (unsigned s = 0; s < V.nsect[prog]; s++)
            for (uint32_t done = 0; done < V.sect[prog][s].len; done += 0x20000, want++)
                if (want >= S.npieces || (S.piece[want].right & 1u << prog) == 0 || S.piece[want].addr != V.sect[prog][s].addr + done ||
                    S.piece[want].len != (V.sect[prog][s].len - done > 0x20000 ? 0x20000 : V.sect[prog][s].len - done))
                    same = false;
        if (same && want == S.npieces && want != 0)
            S.program = prog;
    }
    if (S.program == 0) {
        sim_bad("the chip was started with what is neither program of the file", S.npieces);
        return;
    }
    if (S.int_mask != INI_SET_MASK)
        sim_bad("the firmware starts and may not interrupt", S.int_mask);
    if (S.reg[FH_KW_MEM_ADDR_REG / 4] == 0)
        sim_bad("the firmware starts with no keep-warm page", 0);
    S.starts[S.program]++;
    S.nlog = 0;
    S.cmd_read = 0;
    S.rx_at = 0;
    S.closed = 0;
    if (S.no_alive)
        return;
    /* The fourth is a layout no driver knows yet: longer, the status where it always is, the scheduler elsewhere. */
    static const unsigned size[5] = { 0, 44, 64, 68, 76 }, base[5] = { 0, 40, 40, 40, 72 };
    uint8_t *p = say(CMD_ALIVE, 0x80, 0, size[S.alive_version]);
    w16(p, S.alive_status);
    w32(p + base[S.alive_version], SCHED_BASE);
    if (S.alive_version == 4)
        w32(p + 40, 0x00123400);   /* what a driver that guessed would take for the scheduler's place */
}

/* ---- the firmware's commands ---- */

static void logcmd(uint16_t code)
{
    if (S.nlog < LOG_MAX)
        S.log[S.nlog++] = code;
    S.ncommands++;
}

/* The calibration the init program makes: its results, each a notification, then its last word. */
static void calibrate(void)
{
    static const struct { uint16_t type, group, len; } made[] = {
        { 1, 0, 60 }, { 2, 0, 580 }, { 4, 0, 300 }, { 4, 1, 301 }, { 4, 2, 302 }, { 4, 3, 303 },
        { 5, 0, 20 }, { 5, 1, 21 }, { 5, 2, 22 }, { 5, 3, 23 }, { 5, 4, 24 },
        { 4, 9, 30 },   /* a group there is no place for: dropped */
        { 9, 0, 30 },   /* and a kind there is none of */
        { 2, 0, 577 },  /* the second of a kind replaces the first */
    };
    S.ncalib = 0;
    if (!S.no_calib) {
        /* Results far larger than any chip's, over and over: more than the driver has room for. */
        for (unsigned i = 0; S.huge_calib && i < 18; i++) {
            uint8_t *p = say(CMD_CALIB_RES_NOTIF_PHY_DB, 0x80, 0, 4 + 3900);
            w16(p, 2);
            w16(p + 2, 3900);
        }
        for (unsigned i = 0; i < sizeof(made) / sizeof(made[0]); i++) {
            uint32_t len = made[i].len;
            uint8_t *p = say(CMD_CALIB_RES_NOTIF_PHY_DB, 0x80, 0, 4 + len);
            w16(p, made[i].type);
            w16(p + 2, (uint16_t)len);
            for (uint32_t k = 0; k < len; k++)
                p[4 + k] = (uint8_t)(made[i].type * 16 + made[i].group * 3 + k + i);
            if (made[i].type >= 4)
                w16(p + 4, made[i].group);
            /* What the regular program must be given back, in the order it is given: the configuration, what holds
             * for every channel, then each kind by group; the last of each that has a place. */
            bool kept = (made[i].type == 1 || made[i].type == 2 || made[i].type == 4 || made[i].type == 5) &&
                        made[i].group < 9 && i != 1;
            if (kept) {
                unsigned at = S.ncalib++;
                while (at > 0 && S.calib[at - 1].type * 16 + S.calib[at - 1].group > made[i].type * 16 + made[i].group) {
                    S.calib[at] = S.calib[at - 1];
                    at--;
                }
                S.calib[at].type = made[i].type;
                S.calib[at].group = made[i].group;
                S.calib[at].len = (uint16_t)len;
                memcpy(S.calib[at].data, p + 4, len);
            }
        }
    }
    if (!S.no_init_complete)
        say(CMD_INIT_COMPLETE_NOTIF, 0x80, 0, 0);
}

/* The channels the chip's memory allows: the low band whole but 14, and four of the high band. */
static const uint8_t g_nvm_channels[39] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14,
    36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165,
};
static const uint8_t g_mac[6] = { 0x3c, 0xa9, 0xf4, 0x12, 0x34, 0x56 };
static bool g_band5;
static uint8_t g_allowed[39];
static unsigned g_nallowed;

static void nvm_make(bool band5)
{
    memset(S.nvm_hw, 0xA5, sizeof(S.nvm_hw));
    memset(S.nvm_sw, 0, sizeof(S.nvm_sw));
    /* The address at word 0x15, each pair of bytes swapped. */
    for (unsigned i = 0; i < 6; i++)
        S.nvm_hw[0x15 * 2 + (i ^ 1)] = g_mac[i];
    w16(S.nvm_sw + 0, 0x0c11);                       /* the version */
    w16(S.nvm_sw + 2 * 2, band5 ? 0x0003 : 0x0001);  /* what the radio can do: the low band, and the high one */
    g_band5 = band5;
    g_nallowed = 0;
    for (unsigned i = 0; i < 39; i++) {
        bool valid = g_nvm_channels[i] != 14 &&
                     (i < 14 || g_nvm_channels[i] <= 48 || g_nvm_channels[i] == 149);
        /* The high band's flags say valid whatever the radio can do: it is the radio's word that counts. */
        w16(S.nvm_sw + 0x20 * 2 + i * 2, valid ? 0x00a1 : 0x00a0);
        if (valid && (i < 14 || band5))
            g_allowed[g_nallowed++] = g_nvm_channels[i];
    }
}

/* A scan request must be what the firmware's interface says: its size for the file's count of channel places,
 * every allowed channel once, the timings, and a probe request the chip can send. */
static void check_scan(const uint8_t *p, uint32_t len)
{
    uint32_t places = V.scan_channels;
    if (len != 764 + 12 * places + 528) {
        sim_bad("a scan request's size", len);
        return;
    }
    uint32_t flags = r32(p + 12);
    bool named = p[56 + 1] != 0;
    if (p[4] != g_nallowed)
        sim_bad("a scan request's count of channels", p[4]);
    if (p[5] != 10 || p[6] != 110 || p[7] != 44 || p[8] != 90)
        sim_bad("a scan request's dwell times", p[6]);
    /* Receive on the chip's one antenna (A), forced. */
    if (r16(p + 10) != ((1 << 1) | (1 << 7) | (1 << 4) | 1))
        sim_bad("a scan request's receive chains", r16(p + 10));
    if ((flags & ~0x40u) != (0x1u | 0x8u | 0x80u | (named ? 0x4u : 0x2u)))
        sim_bad("a scan request's flags", flags);
    if (((flags & 0x40) != 0) != ((V.capa0 & 0x600) == 0x600))
        sim_bad("a scan request's radio measurement flag", flags);
    if (r32(p + 16) != 0 || r32(p + 20) != 0 || r32(p + 24) != 1 || r32(p + 28) != (0x4 | 0x40))
        sim_bad("a scan request's times, bands or filter", r32(p + 28));
    for (unsigned band = 0; band < 2; band++) {
        const uint8_t *t = p + 32 + band * 12;
        /* 6 Mbit/s on antenna A, sequence numbers from the firmware, as the station that scans. */
        if (r32(t) != (0x2000 | 0x1000) || r32(t + 4) != (0xd | 1 << 14) || t[8] != 1)
            sim_bad("a scan request's way of sending", r32(t + 4));
    }
    if (p[56] != 0 || p[57] > 32)
        sim_bad("a scan request's name", p[57]);
    if (r32(p + 736) != 2 || r32(p + 740) != 1 || r32(p + 744) != 0)
        sim_bad("a scan request's priority or passes", r32(p + 740));
    if (p[748 + 2] != 1 || p[748 + 3] != 1 || r16(p + 756 + 2) != 1 || r16(p + 760 + 2) != 1)
        sim_bad("a scan request's plan", p[750]);
    for (unsigned i = 0; i < places; i++) {
        const uint8_t *c = p + 764 + i * 12;
        if (i < g_nallowed) {
            if (r16(c + 4) != g_allowed[i] || r16(c + 6) != 1 || r32(c + 8) != 0 ||
                r32(c) != (0x10000000u | (named ? 2u : 0u)))
                sim_bad("a scan request's channel", r16(c + 4));
        } else if (r32(c) != 0 || r32(c + 4) != 0 || r32(c + 8) != 0)
            sim_bad("a scan request's unused channel place", i);
    }
    const uint8_t *q = p + 764 + 12 * places, *f = q + 16;
    static const uint8_t low[16] = { 1, 8, 2, 4, 11, 22, 12, 18, 24, 36, 50, 4, 48, 72, 96, 108 };
    static const uint8_t high[10] = { 1, 8, 12, 18, 24, 36, 48, 72, 96, 108 };
    bool ds = (V.capa0 & 0x200) != 0;
    unsigned low_len = 16 + (ds ? 3 : 0);
    if (r16(q) != 0 || r16(q + 2) != 26 || r16(q + 4) != 26 || r16(q + 6) != low_len)
        sim_bad("a probe request's header or low band's place", r16(q + 6));
    if (f[0] != 0x40 || f[1] != 0 || memcmp(f + 4, "\xff\xff\xff\xff\xff\xff", 6) != 0 || memcmp(f + 10, g_mac, 6) != 0 ||
        memcmp(f + 16, "\xff\xff\xff\xff\xff\xff", 6) != 0 || f[24] != 0 || f[25] != 0)
        sim_bad("a probe request's header", f[0]);
    if (memcmp(f + 26, low, 16) != 0 || (ds && memcmp(f + 42, "\x03\x01\x00", 3) != 0))
        sim_bad("a probe request's low band", f[26]);
    if (g_band5) {
        if (r16(q + 8) != 26 + low_len || r16(q + 10) != 10 || memcmp(f + 26 + low_len, high, 10) != 0)
            sim_bad("a probe request's high band", r16(q + 10));
        if (r16(q + 12) != 26 + low_len + 10 || r16(q + 14) != 0)
            sim_bad("a probe request's common part", r16(q + 12));
    } else if (r16(q + 8) != 0 || r16(q + 10) != 0 || r16(q + 12) != 26 + low_len || r16(q + 14) != 0)
        sim_bad("a probe request's high band, which the radio has not", r16(q + 10));
}

/* One command: checked against what the running program expects, and answered. */
static void command(const uint8_t *cmd, uint32_t total, unsigned idx)
{
    bool wide_hdr = cmd[1] != 0;
    uint16_t code = wide_hdr ? (uint16_t)(cmd[1] << 8 | cmd[0]) : cmd[0];
    uint32_t head = wide_hdr ? 8 : 4, len = total - head;
    const uint8_t *p = cmd + head;
    if (cmd[2] != idx || cmd[3] != 0)
        sim_bad("a command's place in its header", cmd[2]);
    if (wide_hdr && (r16(cmd + 4) != len || cmd[7] != 0))
        sim_bad("a wide command's length or version", r16(cmd + 4));
    if (S.program == 0) {
        sim_bad("a command and no firmware runs", code);
        return;
    }
    logcmd(code);
    if (code == S.lose_cmd)
        return;
    if (code == S.fail_cmd && ++S.fail_seen > S.fail_after) {
        uint8_t *r = say(code, 0, (uint8_t)idx, 4);
        r[-3] |= 0x40;   /* IWM_CMD_FAILED_MSK, in the header's flags */
        return;
    }
    uint32_t prog_phy = V.phy_sku;
    switch (code) {
    case CMD_BT_CONFIG:
        if (len != 8 || r32(p) != 3 || r32(p + 4) != 0x10)
            sim_bad("the Bluetooth coexistence command", r32(p));
        S.bt = true;
        break;
    case CMD_NVM_ACCESS: {
        if (S.program != 1)
            sim_bad("the chip's memory is read from the init program only", code);
        if (len != 8 || p[0] != 0 || p[1] != 0 || r16(p + 4) != 0 || r16(p + 6) != 2048 || r16(p + 2) > 1) {
            sim_bad("a read of the chip's memory", r16(p + 2));
            break;
        }
        const uint8_t *from = r16(p + 2) == 0 ? S.nvm_hw : S.nvm_sw;
        uint16_t n = r16(p + 2) == 0 ? sizeof(S.nvm_hw) : sizeof(S.nvm_sw);
        if (S.nvm_short != 0)
            n = S.nvm_short;
        uint8_t *r = say(code, 0, (uint8_t)idx, 8 + n);
        w16(r + 0, 0);
        w16(r + 2, n);
        w16(r + 4, r16(p + 2));
        w16(r + 6, S.nvm_status);
        memcpy(r + 8, from, n);
        return;
    }
    case CMD_SF_CFG:
        if (len != 92 || r32(p) != 3 || r32(p + 4) != 0x1000 || r32(p + 8) != 0x2000 || r32(p + 12) != 1000000 ||
            r32(p + 12 + 36) != 1000000 || r32(p + 52) != 400 || r32(p + 56) != 160 || r32(p + 88) != 160)
            sim_bad("the smart FIFO command", r32(p));
        S.sf = true;
        break;
    case CMD_TX_ANT_CONFIGURATION:
        if (len != 4 || r32(p) != ((prog_phy >> 16) & 0xf))
            sim_bad("the transmit antennas", r32(p));
        S.tx_ant = true;
        break;
    case CMD_PHY_CONFIGURATION:
        if (len != 12 || r32(p) != prog_phy || r32(p + 4) != V.calib_flow[S.program] ||
            r32(p + 8) != V.calib_event[S.program])
            sim_bad("the radio's configuration", r32(p + 8));
        if (!S.tx_ant)
            sim_bad("the radio's configuration before the antennas", 0);
        if (S.program == 2 && S.calib_got != S.ncalib)
            sim_bad("the radio's configuration before every calibration result", S.calib_got);
        S.phy_cfg = true;
        say(code, 0, (uint8_t)idx, 0);
        if (S.program == 1)
            calibrate();
        return;
    case CMD_PHY_DB: {
        if (S.program != 2 || len < 4 || len != 4u + r16(p + 2)) {
            sim_bad("a calibration result handed back", len);
            break;
        }
        /* An empty first or second result is sent as iwm(4) sends it; anything else must be the next one made. */
        if (r16(p + 2) == 0 && r16(p) <= 2 && S.ncalib == 0)
            break;
        if (S.calib_got >= S.ncalib || S.calib[S.calib_got].type != r16(p) || S.calib[S.calib_got].len != r16(p + 2) ||
            memcmp(S.calib[S.calib_got].data, p + 4, r16(p + 2)) != 0)
            sim_bad("a calibration result that is not the next the init program made", r16(p));
        S.calib_got++;
        break;
    }
    case CMD_DQA_ENABLE:
        if (len != 4 || r32(p) != 0 || !S.bt || !S.phy_cfg)
            sim_bad("the queue numbering command", r32(p));
        S.dqa = true;
        break;
    case CMD_SCD_QUEUE_CFG: {
        if (len != 12 || !S.dqa || p[3] >= 31 || p[4] != 1 || p[5] != 0 || p[7] != 64 || r16(p + 8) != 0) {
            sim_bad("a queue's set-up", p[3]);
            break;
        }
        unsigned q = p[3];
        bool aux = q == 1 && p[1] == 1 && p[6] == 5 && p[2] == 8;
        bool data = q >= 5 && q <= 8 && p[1] == 0 && p[2] == 0 && p[6] == (const uint8_t[]){ 1, 0, 2, 3 }[q - 5];
        if (!aux && !data)
            sim_bad("a queue this firmware has no use for", q);
        if (!S.queue_placed[q])
            sim_bad("a queue set up without its place written", q);
        S.queue_enabled[q] = true;
        S.queue_sta[q] = p[1];
        S.queue_fifo[q] = p[6];
        break;
    }
    case CMD_ADD_STA: {
        if (len != 44 || p[16] != 1 || r32(p + 4) != 4 || r32(p + 40) != (1u << 1) || r16(p + 2) != 0xffff ||
            !S.queue_enabled[1])
            sim_bad("the station that scans", p[16]);
        S.aux_sta = true;
        uint8_t *r = say(code, 0, (uint8_t)idx, 4);
        w32(r, 1);   /* IWM_ADD_STA_SUCCESS */
        return;
    }
    case CMD_PHY_CONTEXT:
        if (len != 36 || r32(p) != S.phy_contexts || r32(p + 4) != 1 || r32(p + 8) != 0 || p[16] != 1 || p[17] != 1 ||
            p[18] != 0 || p[19] != 0 || r32(p + 20) != 1 || r32(p + 24) != ((1u << 1) | (1u << 10) | (1u << 12)) ||
            !S.aux_sta)
            sim_bad("a radio context", r32(p));
        S.phy_contexts++;
        break;
    case CMD_THERMAL_MNG_BACKOFF:
        if (len != 4 || r32(p) != 0 || S.phy_contexts != 3)
            sim_bad("the heat backoff", r32(p));
        S.backoff = true;
        break;
    case CMD_LTR_CONFIG:
        if (len != 32 || r32(p) != 1 || !S.backoff)
            sim_bad("the LTR command", r32(p));
        S.ltr = true;
        break;
    case CMD_POWER_TABLE:
        if (len != 4 || r16(p) != 1 || !S.backoff)
            sim_bad("the power command", r16(p));
        S.power = true;
        break;
    case CMD_BEACON_FILTERING: {
        static const uint8_t zero[44];
        if (len != 44 || memcmp(p, zero, 44) != 0 || !S.queue_enabled[5] || !S.queue_enabled[6] ||
            !S.queue_enabled[7] || !S.queue_enabled[8] || !S.power)
            sim_bad("the beacon filter command", len);
        S.beacon_filter_off = true;
        break;
    }
    case CMD_SCAN_OFFLOAD_REQUEST:
        if (S.program != 2 || !S.beacon_filter_off || S.scanning)
            sim_bad("a scan before the firmware is set up, or during one", code);
        check_scan(p, len);
        S.scan_len = len > sizeof(S.scan_req) ? sizeof(S.scan_req) : len;
        memcpy(S.scan_req, p, S.scan_len);
        S.scanning = true;
        S.scans++;
        break;
    default:
        sim_bad("a command this firmware does not know", code);
        break;
    }
    say(code, 0, (uint8_t)idx, 0);
}

/* The command queue was kicked: every command up to the new place is taken. */
static void take_commands(void)
{
    if (!S.kicked)
        return;
    S.kicked = false;
    while (S.cmd_read != S.kick_to) {
        uint64_t ring = (uint64_t)S.reg[0x19d0 / 4] << 8;   /* IWM_FH_MEM_CBBC_QUEUE(0) */
        const uint8_t *tfd = bus(ring + S.cmd_read * 128, 128);
        if (tfd == NULL)
            return;
        uint32_t len = r16(tfd + 8) >> 4;
        uint64_t pa = r32(tfd + 4) | (uint64_t)(r16(tfd + 8) & 0xf) << 32;
        if (tfd[3] != 1 || len < 4)
            sim_bad("a command's descriptor", tfd[3]);
        /* The scheduler's count for the place: the command's two words, in double words as the file's flags say. */
        const uint8_t *bc = bus((uint64_t)*prph(SCD_DRAM_BASE_ADDR) << 10, 640);
        uint16_t want = (V.flags & 0x10) != 0 ? 2 : 8;
        if (bc != NULL && (r16(bc + S.cmd_read * 2) != want || (S.cmd_read < 64 && r16(bc + (256 + S.cmd_read) * 2) != want)))
            sim_bad("the scheduler's byte count for a command", r16(bc + S.cmd_read * 2));
        const uint8_t *cmd = bus(pa, len);
        if (cmd == NULL)
            return;
        uint8_t copy[4096];
        memcpy(copy, cmd, len);
        unsigned idx = S.cmd_read;
        S.cmd_read = (S.cmd_read + 1) & 255;
        command(copy, len, idx);
    }
}

/* ---- the registers ---- */

uint32_t sim_rd32(const void *a, uint64_t off)
{
    (void)a;
    if (S.gone)
        return 0xffffffffu;
    switch (off) {
    case CSR_HW_IF_CONFIG_REG:
        return S.not_ready ? S.hw_if & ~HW_IF_NIC_READY : S.hw_if;
    case CSR_GP_CNTRL:
        return S.gp | ((S.gp & GP_INIT_DONE) != 0 && !S.no_clock ? GP_MAC_CLOCK_READY : 0) |
               (S.radio_off ? 0 : GP_HW_RF_KILL_SW);
    case CSR_RESET:
        return S.reset_reg;
    case CSR_HW_REV:
        return 0x00000164;
    case CSR_INT:
        return S.int_cause;
    case CSR_INT_MASK:
        return S.int_mask;
    case CSR_FH_INT_STATUS:
        return S.fh_int;
    case HBUS_TARG_PRPH_RDAT:
        if (!awake())
            sim_bad("an inner register read while the chip may sleep", S.prph_raddr);
        return *prph(S.prph_raddr);
    case FH_TSSR_TX_STATUS_REG:
        return S.tx_busy ? 0 : 0x00ff0000;
    case FH_MEM_RSSR_RX_STATUS_REG:
        return (S.reg[FH_MEM_RCSR_CHNL0_CONFIG_REG / 4] & 0x80000000u) != 0 ? 0 : 0x01000000;
    default:
        if (off >= 0x2000 || off % 4 != 0) {
            sim_bad("a register that is none", (uint32_t)off);
            return 0;
        }
        return S.reg[off / 4];
    }
}

/* The chip is told to read the driver's memory: the stores to it were ordered first, since the last time. */
static void bell(const char *what, uint32_t v)
{
    if (!g_ordered) {
        fprintf(stderr, "iwm sim: %s handed over with its memory not ordered first (0x%x)\n", what, v);
        g_bad++;
    }
    g_ordered = false;
}

/* A piece of firmware goes from the driver's memory into the chip's. */
static void load_piece(void)
{
    uint32_t addr = S.reg[FH_SRVC_SRAM_ADDR / 4], ctrl1 = S.reg[FH_TFDIB_CTRL1_SRVC / 4];
    uint64_t pa = S.reg[FH_TFDIB_CTRL0_SRVC / 4] | (uint64_t)(ctrl1 >> 28) << 32;
    uint32_t len = ctrl1 & 0x0fffffff;
    if (!awake())
        sim_bad("firmware loaded while the chip may sleep", addr);
    if (S.reg[FH_TCSR_BUF_STS(9) / 4] != (1u << 20 | 1u << 12 | 3))
        sim_bad("the service channel's buffer status", S.reg[FH_TCSR_BUF_STS(9) / 4]);
    if (addr == SEPARATOR || addr == 0xaaaabbbbu || len == 0 || len > 0x20000)
        sim_bad("a piece of firmware that is none", addr);
    bool extended = addr >= 0x40000 && addr <= 0x57fff;
    if (extended != ((*prph(LMPM_CHICK) & 1) != 0))
        sim_bad("the extended address space's switch for a piece", addr);
    if ((*prph(APMG_CLK_EN_REG) & 0x200) == 0)
        sim_bad("firmware loaded with the DMA clock off", addr);
    const uint8_t *from = bus(pa, len);
    if (from == NULL || S.npieces == 32)
        return;
    /* Right for a program when it is, byte for byte, the file's bytes for that address in that program. */
    unsigned right = 0;
    for (unsigned prog = 1; prog <= 2; prog++)
        for (unsigned s = 0; s < V.nsect[prog]; s++)
            if (addr >= V.sect[prog][s].addr && addr - V.sect[prog][s].addr + len <= V.sect[prog][s].len &&
                memcmp(from, V.sect[prog][s].data + (addr - V.sect[prog][s].addr), len) == 0)
                right |= 1u << prog;
    S.piece[S.npieces].addr = addr;
    S.piece[S.npieces].len = len;
    S.piece[S.npieces++].right = right;
    if (S.lose_piece != 0 && --S.lose_piece == 0)
        return;
    S.fh_int |= 0x1;
    cause(INT_BIT_FH_TX);
}

void sim_wr32(const void *a, uint64_t off, uint32_t v)
{
    (void)a;
    if (S.gone)
        return;
    switch (off) {
    case CSR_HW_IF_CONFIG_REG:
        S.hw_if = v;
        return;
    case CSR_GP_CNTRL:
        S.gp = v & (GP_INIT_DONE | GP_MAC_ACCESS_REQ);
        return;
    case CSR_RESET:
        if ((v & RESET_SW_RESET) != 0) {
            sw_reset();
            S.reset_reg = 0;
            return;
        }
        if ((v & RESET_STOP_MASTER) != 0) {
            S.reset_reg |= RESET_STOP_MASTER | RESET_MASTER_DISABLED;
            return;
        }
        if (v == 0 && S.program == 0 && S.npieces != 0)
            cpu_start();
        else if (v == 0)
            sim_bad("the chip's processor let run with nothing loaded", S.npieces);
        return;
    case CSR_INT:
        S.int_cause &= ~v;
        return;
    case CSR_FH_INT_STATUS:
        S.fh_int &= ~v;
        return;
    case CSR_INT_MASK:
        S.int_mask = v;
        if ((S.int_cause & S.int_mask) != 0 && S.msi_enabled)
            S.msi_pending = true;
        return;
    case CSR_DRAM_INT_TBL_REG:
        S.ict = (v & 0x80000000u) != 0;
        if (S.ict && (v & 0x18000000u) != 0x18000000u)
            sim_bad("the interrupt table's switches", v);
        S.ict_pa = (uint64_t)(v & 0x000fffff) << 12;
        S.ict_at = 0;
        return;
    case HBUS_TARG_PRPH_RADDR:
    case HBUS_TARG_PRPH_WADDR:
        if ((v >> 24) != 3)
            sim_bad("an inner register's address without its length", v);
        if (off == HBUS_TARG_PRPH_RADDR)
            S.prph_raddr = v & 0x000fffff;
        else
            S.prph_waddr = v & 0x000fffff;
        return;
    case HBUS_TARG_PRPH_WDAT:
        if (!awake())
            sim_bad("an inner register written while the chip may sleep", S.prph_waddr);
        *prph(S.prph_waddr) = v;
        return;
    case HBUS_TARG_MEM_WADDR:
        S.mem_waddr = v;
        return;
    case HBUS_TARG_MEM_WDAT:
        if (!awake())
            sim_bad("the chip's memory written while it may sleep", S.mem_waddr);
        if (S.mem_waddr < SCHED_BASE || S.mem_waddr >= SCHED_BASE + sizeof(S.sram) || S.mem_waddr % 4 != 0)
            sim_bad("the chip's memory written outside its scheduler's", S.mem_waddr);
        else
            S.sram[(S.mem_waddr - SCHED_BASE) / 4] = v;
        S.mem_waddr += 4;
        return;
    case HBUS_TARG_WRPTR:
        S.reg[off / 4] = v;
        if ((v >> 8) < 31 && (v & 0xff) == 0)
            S.queue_placed[v >> 8] = true;
        if ((v >> 8) == 0 && S.program != 0 && (v & 0xff) != S.cmd_read) {
            bell("a command", v);
            if (!awake())
                sim_bad("a command sent while the chip may sleep", v);
            if (*prph(SCD_TXFACT) != 0xff || (*prph(SCD_EN_CTRL) & 1) == 0 ||
                (*prph(SCD_QUEUE_STATUS(0)) & (1u << 3 | 7)) != (1u << 3 | 7))
                sim_bad("a command sent with the scheduler or its queue off", *prph(SCD_QUEUE_STATUS(0)));
            S.kicked = true;
            S.kick_to = v & 0xff;
        }
        return;
    default:
        if (off >= 0x2000 || off % 4 != 0) {
            sim_bad("a register that is none", (uint32_t)off);
            return;
        }
        /* The chip takes receive buffers back eight at a time: a place that is no multiple of eight is none. */
        if (off == FH_RSCSR_CHNL0_WPTR && (v % 8 != 0 || v >= 256))
            sim_bad("the receive ring's write pointer", v);
        /* (0 is the ring's reset, written with its channel off: nothing is handed over.) */
        if (off == FH_RSCSR_CHNL0_WPTR && v != 0)
            bell("receive buffers", v);
        S.reg[off / 4] = v;
        if (off == FH_TCSR_CONFIG(9) && (v & 0x80000000u) != 0) {
            bell("a piece of firmware", v);
            load_piece();
        }
        return;
    }
}

void sim_wr8(const void *a, uint64_t off, uint8_t v)
{
    (void)a;
    if (S.gone)
        return;
    if (off != CSR_INT_COALESCING && off != 0x005) {
        sim_bad("a byte written to a register that takes none", (uint32_t)off);
        return;
    }
    /* The interrupt coalescing timer's byte and, beside it, the periodic interrupt's. */
    uint32_t shift = (uint32_t)(off - CSR_INT_COALESCING) * 8;
    S.reg[CSR_INT_COALESCING / 4] = (S.reg[CSR_INT_COALESCING / 4] & ~(0xffu << shift)) | (uint32_t)v << shift;
}

/* ---- PCI ---- */

static struct pci_device g_pdev;
static struct pci_driver *g_driver;
static bool g_no_msi, g_dma_retained, g_map_refused;
static uint16_t g_cfg[128];   /* configuration space, 16-bit words */

int pci_register_driver(struct pci_driver *d) { g_driver = d; return 0; }
void pci_unregister_driver(struct pci_driver *d) { EXPECT(d == g_driver); g_driver = NULL; }
uint16_t pci_cfg_read16(const struct pci_device *p, uint16_t off) { (void)p; return g_cfg[off / 2]; }
void pci_cfg_write16(const struct pci_device *p, uint16_t off, uint16_t v) { (void)p; g_cfg[off / 2] = v; }
uint8_t pci_find_capability(const struct pci_device *p, uint8_t id, uint8_t prev)
{
    (void)p; (void)prev;
    return id == 0x10 ? 0x50 : 0;
}
void pci_enable_device(struct pci_device *p, bool master) { (void)p; EXPECT(master); }
vaddr_t pci_map_bar(struct pci_device *p, unsigned bar)
{
    (void)p;
    if (bar != 0 || g_map_refused)
        return 0;
    g_maps++;
    return 0x1000;   /* never dereferenced */
}
void device_unmap_mmio(vaddr_t va) { EXPECT(va == 0x1000); g_maps--; }
int pci_msi_enable(struct pci_device *p, interrupt_handler_fn fn, void *arg, const char *name, unsigned cpu)
{
    (void)p; (void)name; (void)cpu;
    if (g_no_msi)
        return -ENODEV;
    S.handler = fn;
    S.handler_arg = arg;
    S.msi_enabled = true;
    return 77;
}
void pci_msi_disable(struct pci_device *p) { (void)p; S.msi_enabled = false; S.msi_pending = false; }
void synchronize_irq(unsigned vector) { EXPECT(vector == 77); }
void device_retain_dma(struct device *dev) { dev->dma_retained = g_dma_retained = true; }
const char *cosmo_drv_device_name(const struct device *dev) { return dev->name; }
bool cosmo_drv_selftest(void) { return false; }
void cosmo_drv_klog(unsigned level, const char *fmt, const char *s, uint64_t v) { (void)level; (void)fmt; (void)s; (void)v; }

/* The device API's virtio half is compiled into every module; this driver calls none of it. */
int virtio_register_driver(struct virtio_driver *d) { (void)d; abort(); }

/* The interrupts the chip owes, as the kernel would take them: with no spin lock held. */
static void deliver_irqs(void)
{
    for (unsigned guard = 0; S.msi_pending && guard < 100; guard++) {
        EXPECT(harness_locks_held() == 0);
        S.msi_pending = false;
        S.msis++;
        S.handler(77, NULL, S.handler_arg);
    }
    EXPECT(!S.msi_pending);
}

/* Time passes: the firmware takes its commands and says what it has to say, and the chip interrupts. */
static void tick(void)
{
    take_commands();
    deliver();
    if (S.msi_enabled)
        deliver_irqs();
}

static uint64_t g_slept_ns, g_spun_us;
void thread_sleep_ns(uint64_t ns)
{
    EXPECT(harness_locks_held() == 0);
    g_slept_ns += ns;
    tick();
}
void udelay(uint64_t us) { g_spun_us += us; }

/* ---- the Wi-Fi layer ---- */

static const struct wlan_ops *g_ops;
static void *g_arg;
static int g_register_rc, g_address_rc;
static unsigned g_registered, g_unregistered, g_addressed;
static uint8_t g_address[6];
static unsigned g_frames, g_dones;
static uint8_t g_frame[2048];
static uint32_t g_frame_len;
static uint8_t g_frame_channel;
static int g_frame_rssi;
static uint32_t g_done_id;
static int g_done_status;

int32_t wlan_register(void *arg, const struct wlan_ops *ops, const uint8_t *mac)
{
    static const uint8_t none[6];
    EXPECT(memcmp(mac, none, 6) == 0);   /* the chip tells its address only once its firmware runs */
    EXPECT(harness_locks_held() == 0);
    if (g_register_rc != 0)
        return g_register_rc;
    g_arg = arg;
    g_ops = ops;
    g_registered++;
    return 1;   /* wlan1: not the index a driver would assume */
}
int32_t wlan_address(uint32_t index, const uint8_t *mac)
{
    EXPECT(index == 1 && harness_locks_held() == 0);
    g_addressed++;
    memcpy(g_address, mac, 6);
    return g_address_rc;
}
void wlan_unregister(uint32_t index)
{
    EXPECT(index == 1 && harness_locks_held() == 0);
    g_unregistered++;
    g_ops = NULL;
}
void wlan_rx(uint32_t index, const uint8_t *frame, uint32_t len, uint8_t channel, int32_t rssi)
{
    EXPECT(index == 1 && g_ops != NULL && len <= sizeof(g_frame));
    g_frames++;
    g_frame_len = len;
    memcpy(g_frame, frame, len > sizeof(g_frame) ? sizeof(g_frame) : len);
    g_frame_channel = channel;
    g_frame_rssi = rssi;
}
void wlan_scan_done(uint32_t index, uint32_t id, int32_t status)
{
    EXPECT(index == 1 && g_ops != NULL);
    g_dones++;
    g_done_id = id;
    g_done_status = status;
}

/* ---- the log ---- */

static char g_log[16384];
static void log_hook(int level, const char *line)
{
    (void)level;
    size_t n = strlen(g_log);
    snprintf(g_log + n, sizeof(g_log) - n, "%s\n", line);
}
static bool logged(const char *text) { return strstr(g_log, text) != NULL; }

/* ---- a test's device ---- */

static bool g_real_file;

static void setup(void)
{
    memset(&S, 0, sizeof(S));
    S.alive_status = 0xcafe;
    S.alive_version = 2;
    if (!g_real_file) {
        file_spec_default();
        file_make();
    }
    file_view();
    nvm_make(true);
    memset(&g_pdev, 0, sizeof(g_pdev));
    snprintf(g_pdev.dev.name, sizeof(g_pdev.dev.name), "pci:05:00.0");
    g_pdev.vendor = 0x8086;
    g_pdev.device = 0x08b3;
    memset(g_cfg, 0, sizeof(g_cfg));
    g_cfg[0x40 / 2] = 0x7f12;              /* the retry timeout in the high byte, something to keep in the low */
    g_cfg[(0x50 + 0x10) / 2] = 0x0142;     /* the link's control: ASPM L1 on */
    g_alloc_fail_at = g_dma_allocs = g_kmalloc_fail_at = g_kmalloc_count = 0;
    g_dma_next = 0x20000000;
    g_no_msi = g_dma_retained = g_map_refused = false;
    g_file_rc = 0;
    g_file_loads = 0;
    g_register_rc = g_address_rc = 0;
    g_registered = g_unregistered = g_addressed = g_frames = g_dones = 0;
    memset(g_address, 0, 6);
    g_ops = NULL;
    g_bad = 0;
    g_log[0] = '\0';
    harness_klog_hook = log_hook;
    EXPECT(iwm_module_init() == 0);
}

static int probe(void) { return g_driver->probe(&g_pdev, &g_driver->ids[0]); }

static void check_nothing_held(void)
{
    EXPECT(g_kmallocs == 0);
    EXPECT(g_maps == 0);
    EXPECT(g_dma_live == 0);
    EXPECT(g_firmwares == 0);
    EXPECT(!S.msi_enabled);
    EXPECT(harness_locks_held() == 0);
}

/* The chip as a driver must leave it: reset, nothing may interrupt, its DMA off. */
static void check_stopped(void)
{
    EXPECT(S.program == 0 && S.int_mask == 0 && !S.ict);
    EXPECT((S.gp & GP_INIT_DONE) == 0);
}

static void teardown(void)
{
    g_driver->remove(&g_pdev);
    EXPECT(g_unregistered == 1 && g_ops == NULL);
    check_stopped();
    check_nothing_held();
    EXPECT(g_bad == 0);
    iwm_module_shutdown();
    EXPECT(g_driver == NULL);
}

static uint32_t g_scan_id = 100;
static int scan_named(const char *name)
{
    struct wlan_scan req;
    static const uint8_t low[16] = { 1, 8, 2, 4, 11, 22, 12, 18, 24, 36, 50, 4, 48, 72, 96, 108 };
    static const uint8_t high[10] = { 1, 8, 12, 18, 24, 36, 48, 72, 96, 108 };
    memset(&req, 0, sizeof(req));
    req.id = ++g_scan_id;
    req.ssid_len = (uint8_t)strlen(name);
    memcpy(req.ssid, name, req.ssid_len);
    req.low_len = 16;
    memcpy(req.low, low, 16);
    req.high_len = 10;
    memcpy(req.high, high, 10);
    EXPECT(g_ops != NULL);
    if (g_ops == NULL)
        return -ENODEV;
    return g_ops->scan(g_arg, &req);
}
static int scan(void) { return scan_named(""); }

/* A frame off the air while the chip scans: the radio's report, then the frame with its status. */
static bool g_short_mpdu;
static void hear_status(const uint8_t *frame, uint16_t len, uint16_t channel, uint8_t energy_a, uint8_t energy_b,
                        uint32_t status, uint8_t cfg_cnt)
{
    uint8_t *p = say(CMD_REPLY_RX_PHY, 0x80, 0, 68);
    p[1] = cfg_cnt;
    w16(p + 22, channel);
    w32(p + 24 + 4, energy_a | (uint32_t)energy_b << 8);
    p = say(CMD_REPLY_RX_MPDU, 0x80, 0, 4 + len + 4u);
    w16(p, len);
    memcpy(p + 4, frame, len);
    w32(p + 4 + len, status);
    if (g_short_mpdu)
        w32(p - 8, 4 + 4 + len);   /* the packet's stated length ends with the frame: the status word follows it */
}
static void hear(const uint8_t *frame, uint16_t len, uint16_t channel, uint8_t energy)
{
    hear_status(frame, len, channel, energy, 0, 3, 0);
}
static void scan_end(void)
{
    EXPECT(S.scanning);
    S.scanning = false;
    uint8_t *p = say(CMD_SCAN_ITERATION_COMPLETE, 0x80, 0, 12);
    p[0] = (uint8_t)g_nallowed;
}
/* Enough time for everything queued to arrive. */
static void run(void)
{
    for (unsigned i = 0; i < 8 || (S.nout != 0 && i < 400); i++)
        tick();
}

/* A beacon: enough of one for a driver, which does not read it. */
static uint16_t beacon(uint8_t *f, uint8_t seed)
{
    memset(f, 0, 64);
    f[0] = 0x80;
    memset(f + 4, 0xff, 6);
    for (unsigned i = 0; i < 6; i++)
        f[10 + i] = f[16 + i] = (uint8_t)(seed + i);
    for (unsigned i = 24; i < 64; i++)
        f[i] = (uint8_t)(seed * 3 + i);
    return 64;
}

/* The commands the regular program takes before it can scan, in iwm_init_hw's order, with `ltr` the LTR command. */
static bool regular_log_is(bool ltr, bool scanned)
{
    uint16_t want[64];
    unsigned n = 0;
    want[n++] = CMD_TX_ANT_CONFIGURATION;
    for (unsigned i = 0; i < 11; i++)
        want[n++] = CMD_PHY_DB;
    want[n++] = CMD_PHY_CONFIGURATION;
    want[n++] = CMD_BT_CONFIG;
    want[n++] = CMD_DQA_ENABLE;
    want[n++] = CMD_SCD_QUEUE_CFG;
    want[n++] = CMD_ADD_STA;
    for (unsigned i = 0; i < 3; i++)
        want[n++] = CMD_PHY_CONTEXT;
    want[n++] = CMD_THERMAL_MNG_BACKOFF;
    if (ltr)
        want[n++] = CMD_LTR_CONFIG;
    want[n++] = CMD_POWER_TABLE;
    for (unsigned i = 0; i < 4; i++)
        want[n++] = CMD_SCD_QUEUE_CFG;
    want[n++] = CMD_BEACON_FILTERING;
    if (scanned)
        want[n++] = CMD_SCAN_OFFLOAD_REQUEST;
    if (S.nlog != n || memcmp(S.log, want, n * sizeof(want[0])) != 0) {
        fprintf(stderr, "iwm sim: the regular program took %u commands:", S.nlog);
        for (unsigned i = 0; i < S.nlog; i++)
            fprintf(stderr, " %x", S.log[i]);
        fprintf(stderr, "\n");
        return false;
    }
    return true;
}

/* The chip as the regular program runs in it, ready to scan. */
static void check_running(void)
{
    EXPECT(S.program == 2 && S.ict && S.int_mask == INI_SET_MASK);
    EXPECT(S.dqa && S.aux_sta && S.power && S.beacon_filter_off && S.phy_contexts == 3 && S.calib_got == S.ncalib);
    EXPECT(S.queue_enabled[1] && S.queue_enabled[5] && S.queue_enabled[8] && !S.queue_enabled[2]);
    EXPECT((S.gp & GP_MAC_ACCESS_REQ) == 0);   /* nothing holds the chip awake between commands */
    EXPECT(g_firmwares == 0);                  /* the file is given back once the chip runs */
}

/* ---- the tests ---- */

/* Found, set up, and gone again without ever being used: the chip is not started, and the file not read. */
static void test_probe(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(g_registered == 1 && g_ops != NULL && g_ops->scan != NULL && g_arg != NULL && g_addressed == 0);
    EXPECT(g_cfg[0x40 / 2] == 0x0012);         /* the retry timeout off, its neighbour kept */
    EXPECT(S.msi_enabled && S.int_mask == 0 && S.program == 0 && g_file_loads == 0 && S.npieces == 0);
    EXPECT(g_pdev.dev.dma_mask == 0xffffffffu && g_pdev.dev.drvdata != NULL);
    EXPECT(logged("iwm: pci:05:00.0: Intel Wireless 3160, hw rev 0x164, MSI vector 77, wlan1; its firmware "
                  "/lib/firmware/iwm-3160-17 is loaded at the first scan"));
    /* An interrupt that is not the chip's, on a line it shares with nothing: taken and left. */
    S.msi_pending = true;
    deliver_irqs();
    EXPECT(S.int_mask == 0);
    teardown();
    EXPECT(g_pdev.dev.drvdata == NULL && !g_dma_retained);
}

/* The first scan starts the chip, as iwm_init does: the init program for the chip's memory, again for the
 * calibration, then the regular program, told everything; the address goes to the layer; then the chip scans. */
static void test_first_scan(void)
{
    setup();
    EXPECT(probe() == 0);
    EXPECT(scan() == 0);
    EXPECT(g_bad == 0);
    EXPECT(g_file_loads == 1 && S.starts[1] == 2 && S.starts[2] == 1 && S.sw_resets == 5);
    EXPECT(g_addressed == 1 && memcmp(g_address, g_mac, 6) == 0);
    EXPECT(regular_log_is(false, true));
    check_running();
    EXPECT(S.scanning && S.scans == 1 && g_dones == 0);
    EXPECT(logged("iwm: pci:05:00.0: hw rev 0x160, firmware 17, address 3c:a9:f4:12:34:56, 18 channels"));
    /* The interface register has the radio's kind from the file (type 0, step 2, dash 1) and the chip's step. */
    EXPECT((S.hw_if & 0xfc0f) == (0u << 10 | 2u << 14 | 1u << 12 | 1u << 2 | 0u));
    /* The receive channel: enabled, 256 buffers of 4 KiB, interrupts to the host. */
    EXPECT(S.reg[FH_MEM_RCSR_CHNL0_CONFIG_REG / 4] == (0x80000000u | 0x4 | 0x1000 | 0x11u << 4 | 8u << 20));
    EXPECT((S.reg[CSR_INT_COALESCING / 4] & 0x800000ffu) == 0x80000040u);

    /* What the chip hears goes up: a beacon with its channel and its strength, the stronger antenna's. */
    uint8_t f[256];
    uint16_t n = beacon(f, 1);
    hear_status(f, n, 6, 61, 48, 3, 0);
    run();
    EXPECT(g_frames == 1 && g_frame_len == 64 && memcmp(g_frame, f, 64) == 0);
    EXPECT(g_frame_channel == 6 && g_frame_rssi == -48);
    /* A data frame of somebody's does not, nor a frame with a bad checksum, nor one that overran, nor one whose
     * radio report is no report, nor one cut short. */
    f[0] = 0x08;
    hear(f, n, 6, 40);
    f[0] = 0x80;
    hear_status(f, n, 6, 40, 0, 2, 0);
    hear_status(f, n, 6, 40, 0, 1, 0);
    hear_status(f, n, 6, 40, 0, 3, 21);
    hear(f, 23, 6, 40);
    run();
    EXPECT(g_frames == 1);
    /* An antenna that reports nothing is not the strongest; one frame of 1500 bytes; many to a buffer. */
    uint8_t big[1500];
    for (unsigned i = 0; i < sizeof(big); i++)
        big[i] = (uint8_t)(i * 5);
    big[0] = 0x50;   /* a probe response */
    hear_status(big, sizeof(big), 149, 0, 77, 3, 0);
    run();
    EXPECT(g_frames == 2 && g_frame_len == 1500 && memcmp(g_frame, big, 1500) == 0);
    EXPECT(g_frame_channel == 149 && g_frame_rssi == -77);
    S.pack = true;
    for (uint8_t i = 0; i < 40; i++) {
        n = beacon(f, i);
        hear(f, n, (uint16_t)(1 + i % 11), (uint8_t)(30 + i));
    }
    run();
    EXPECT(g_frames == 42 && g_frame[10] == 39 && g_frame_channel == 1 + 39 % 11 && g_frame_rssi == -69);
    S.pack = false;
    /* The scan's end goes up once, with the id the layer gave. */
    EXPECT(g_dones == 0);
    scan_end();
    run();
    EXPECT(g_dones == 1 && g_done_id == g_scan_id && g_done_status == 0);
    uint8_t *p = say(CMD_SCAN_ITERATION_COMPLETE, 0x80, 0, 12);   /* a second end is nobody's */
    (void)p;
    run();
    EXPECT(g_dones == 1);

    /* The next scan finds the chip running: no file, no program loaded again. By name it asks. */
    unsigned commands = S.ncommands;
    EXPECT(scan_named("Home") == 0);
    EXPECT(g_file_loads == 1 && S.starts[1] == 2 && S.starts[2] == 1 && S.ncommands == commands + 1 && g_addressed == 1);
    EXPECT(S.scan_req[56] == 0 && S.scan_req[57] == 4 && memcmp(S.scan_req + 58, "Home", 4) == 0);
    EXPECT((r32(S.scan_req + 12) & 0x6) == 0x4);
    scan_end();
    run();
    EXPECT(g_dones == 2 && g_done_id == g_scan_id);
    /* Frames between scans still go up: the layer keeps what announces a network. */
    n = beacon(f, 200);
    hear(f, n, 11, 55);
    run();
    EXPECT(g_frames == 43);
    EXPECT(g_bad == 0);
    teardown();
}

/* More frames than the ring has buffers, over many interrupts: the ring wraps, and nothing is lost or seen twice. */
static void test_ring_wraps(void)
{
    setup();
    EXPECT(probe() == 0 && scan() == 0);
    uint8_t f[64];
    for (unsigned i = 0; i < 1000; i++) {
        uint16_t n = beacon(f, (uint8_t)i);
        f[30] = (uint8_t)(i >> 8);
        hear(f, n, 1, 50);
        if (i % 7 == 0) {
            run();
            EXPECT(g_frames == i + 1 && g_frame[10] == (uint8_t)i && g_frame[30] == (uint8_t)(i >> 8));
        }
    }
    run();
    EXPECT(g_frames == 1000 && g_frame[10] == (uint8_t)999 && g_frame[30] == (999 >> 8));
    EXPECT(S.nout == 0 && g_bad == 0);
    scan_end();
    run();
    EXPECT(g_dones == 1);
    teardown();
}

/* The firmware's first word comes in one of three layouts; and PCIe LTR, when the machine has it on, is told. */
static void test_variants(void)
{
    for (unsigned version = 1; version <= 3; version += 2) {
        setup();
        S.alive_version = version;
        g_cfg[(0x50 + 0x28) / 2] = 0x0400;    /* LTR on */
        g_cfg[(0x50 + 0x10) / 2] = 0x0140;    /* and ASPM L1 off: L0s stays allowed */
        nvm_make(false);                      /* a radio with the low band only */
        EXPECT(probe() == 0 && scan() == 0 && g_bad == 0);
        EXPECT(regular_log_is(true, true) && S.ltr);
        EXPECT(logged("13 channels"));
        EXPECT((S.reg[0x3c / 4] & 2) == 0);   /* IWM_CSR_GIO_REG's L0S_ENABLED follows the link's L1 */
        check_running();
        teardown();
    }
    /* A file whose flags count the scheduler's bytes singly, and one that fills in the channel of a probe. */
    if (!g_real_file) {
        setup();
        F.flags &= ~0x10u;
        F.capa0 |= 0x600;
        F.second_cpu = true;                  /* and with something after the mark, which is not this chip's */
        F.old_version = true;                 /* and its version the older way */
        file_make();
        file_view();
        EXPECT(probe() == 0 && scan() == 0 && g_bad == 0);
        EXPECT(logged("firmware 16, address"));
        check_running();
        teardown();
    }
}

/* Without the file the chip is not started, and the scan says so; once the file is there, the next scan works. */
static void test_no_file(void)
{
    setup();
    EXPECT(probe() == 0);
    g_file_rc = -ENOENT;
    EXPECT(scan() == -ENOENT);
    EXPECT(logged("cannot read the firmware file /lib/firmware/iwm-3160-17 (-2)") && g_addressed == 0);
    EXPECT(S.program == 0 && S.npieces == 0 && S.sw_resets == 0 && g_dones == 0);
    g_file_rc = 0;
    EXPECT(scan() == 0 && g_addressed == 1 && g_bad == 0);
    check_running();
    teardown();
}

/* A file that is no firmware, or one that expects of its driver what this one does not do, is refused with a line
 * that says why, and the chip is left alone. */
static void test_refused_files(void)
{
    static const struct { int what; const char *why; } cases[] = {
        { 0, "it does not begin as one" }, { 1, "it is cut short" }, { 2, "a program of it is missing or malformed" },
        { 3, "a program of it is missing or malformed" }, { 4, "it has a second program for the chip, or paging" },
        { 5, "it has a second program for the chip, or paging" }, { 6, "it numbers its queues the older way" },
        { 7, "it scans through the newer interface" }, { 8, "it expects set-up commands this driver does not send" },
        { 9, "it expects set-up commands this driver does not send" }, { 10, "its commands have another layout" },
        { 11, "its commands have another layout" }, { 12, "its scan request has another size" },
        { 13, "its scan request has another size" }, { 14, "it does not say which radio it is for" },
        { 15, "a program of it is missing or malformed" }, { 16, "it expects set-up commands this driver does not send" },
        { 17, "its scan request has another size" },
    };
    if (g_real_file)
        return;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        setup();
        switch (cases[i].what) {
        case 0: F.magic = 0x12345678; break;
        case 1: F.cut = true; break;
        case 2: F.no_init = true; break;
        case 3: F.no_regular = true; break;
        case 4: F.paging = true; break;
        case 5: F.cpus = 2; break;
        case 6: F.capa0 &= ~(1u << 12); break;
        case 7: F.capa0 |= 1u << 2; break;
        case 8: F.capa0 |= 1u << 1; break;
        case 9: F.capa2 |= 1u << (74 - 64); break;
        case 10: F.api0 &= ~(1u << 14); break;
        case 11: F.api0 |= 1u << 30; break;
        case 12: F.scan_channels = 0; break;
        case 13: F.scan_channels = 53; break;
        case 14: F.phy_sku = 0; break;
        case 15: F.regular_len[1] = 196609; break;   /* a section larger than any piece of this chip's memory */
        case 16: F.capa1 |= 1u << (48 - 32); break;
        default: F.probe_max = 0x201; break;
        }
        file_make();
        file_view();
        EXPECT(probe() == 0);
        EXPECT(scan() == -EINVAL);
        EXPECT(logged("is not a firmware this driver can run: ") && logged(cases[i].why));
        EXPECT(S.npieces == 0 && S.sw_resets == 0 && g_addressed == 0 && g_bad == 0);
        teardown();
    }
}

/* Each thing that can go wrong while the chip starts: the scan fails with its errno, the chip is left stopped, the
 * file is given back, and once the fault is gone the next scan starts the chip. */
static void test_start_failures(void)
{
    static const struct { int what; int rc; const char *line; } cases[] = {
        { 0, -ETIMEDOUT, "the chip is not ready" },
        { 1, -EIO, "the chip's clock does not settle" },
        { 2, -ETIMEDOUT, "a piece of firmware for 0x00800000, 9000 bytes, did not load" },
        { 3, -ETIMEDOUT, "a piece of firmware for 0x00060000, 5000 bytes, did not load" },
        { 4, -ETIMEDOUT, "the firmware did not start" },
        { 5, -EIO, "the firmware started and says it is not well" },
        { 6, -ETIMEDOUT, "command 0x9b was not answered" },
        { 7, -EIO, "the firmware refused command 0x88" },
        { 8, -EINVAL, NULL },
        { 9, -EINVAL, NULL },
        { 10, -EINVAL, "the chip's memory holds no address or no channel" },
        { 11, -EINVAL, "the chip's memory holds no address or no channel" },
        { 12, -ETIMEDOUT, "the radio's calibration did not finish" },
        { 13, -ETIMEDOUT, "the radio's calibration did not finish" },
        { 14, -ENOMEM, "the radio's calibration is larger than its place" },
        { 15, -ETIMEDOUT, "command 0x6c was not answered" },
        { 16, -EIO, "the firmware refused command 0x18" },
        { 17, -ETIMEDOUT, "command 0x500 was not answered" },
        { 19, -ETIMEDOUT, "command 0xd2 was not answered" },
        { 20, -EPERM, "the radio is switched off" },
        { 21, -EIO, "the firmware refused command 0x51" },
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        setup();
        EXPECT(probe() == 0);
        bool address_known = cases[i].what >= 12;   /* the faults after the chip's memory was read */
        switch (cases[i].what) {
        case 0: S.not_ready = true; break;
        case 1: S.no_clock = true; break;
        case 2: S.lose_piece = 1; break;
        case 3: S.lose_piece = 3; break;
        case 4: S.no_alive = true; break;
        case 5: S.alive_status = 0x1234; break;
        case 6: S.lose_cmd = CMD_BT_CONFIG; break;
        case 7: S.fail_cmd = CMD_NVM_ACCESS; break;
        case 8: S.nvm_status = 1; break;
        case 9: S.nvm_short = 40; break;
        case 10: memset(S.nvm_hw + 0x15 * 2, 0, 6); break;
        case 11: memset(S.nvm_sw + 0x20 * 2, 0, 39 * 2); break;
        case 12: S.no_calib = true; break;
        case 13: S.no_init_complete = true; break;
        case 14: S.huge_calib = true; break;
        case 15: S.lose_cmd = CMD_PHY_DB; break;
        case 16: S.fail_cmd = CMD_ADD_STA; break;
        case 17: S.lose_cmd = CMD_DQA_ENABLE; break;
        case 19: S.lose_cmd = CMD_BEACON_FILTERING; break;
        case 20: S.radio_off = true; break;
        default: S.fail_cmd = CMD_SCAN_OFFLOAD_REQUEST; break;
        }
        if (g_real_file && (cases[i].what == 2 || cases[i].what == 3)) {
            teardown();
            continue;   /* the lines name the made file's sections */
        }
        int rc = scan();
        EXPECT(rc == cases[i].rc);
        if (rc != cases[i].rc)
            fprintf(stderr, "iwm: start failure %d gave %d\n", cases[i].what, rc);
        EXPECT(cases[i].line == NULL || logged(cases[i].line));
        EXPECT(g_firmwares == 0 && g_dones == 0 && g_bad == 0);
        EXPECT(g_addressed == (address_known ? 1u : 0u));
        if (cases[i].what != 21)
            check_stopped();
        /* The fault gone, the next scan works; a chip whose scan request failed is running and scans. */
        S.not_ready = S.no_clock = S.no_alive = S.no_calib = S.no_init_complete = S.huge_calib = S.radio_off = false;
        S.lose_piece = 0;
        S.alive_status = 0xcafe;
        S.lose_cmd = S.fail_cmd = 0;
        S.nvm_status = S.nvm_short = 0;
        nvm_make(true);
        unsigned loads = g_file_loads;
        EXPECT(scan() == 0 && g_addressed == 1 && g_bad == 0);
        EXPECT(g_file_loads == (cases[i].what == 21 ? loads : loads + 1));
        check_running();
        scan_end();
        run();
        EXPECT(g_dones == 1 && g_done_status == 0);
        teardown();
    }
}

/* The firmware or the hardware fails, or the radio is switched off, while the chip runs: a scan that ran is over
 * with an error, nothing more interrupts, and the next scan starts the chip from the beginning. */
static void test_death(void)
{
    static const struct { uint32_t bit; const char *line; } cases[] = {
        { INT_BIT_SW_ERR, "the firmware reports an error; the next scan starts the chip again" },
        { INT_BIT_HW_ERR, "the chip reports a hardware error; the next scan starts the chip again" },
        { INT_BIT_RF_KILL, "the radio was switched off; the next scan starts the chip again" },
    };
    for (unsigned i = 0; i < 3; i++) {
        setup();
        EXPECT(probe() == 0 && scan() == 0);
        if (cases[i].bit == INT_BIT_RF_KILL) {
            /* The switch going on again, or bouncing, is no reason to stop. */
            cause(INT_BIT_RF_KILL);
            run();
            EXPECT(g_dones == 0 && S.int_mask == INI_SET_MASK);
            S.radio_off = true;
        }
        cause(cases[i].bit);
        run();
        EXPECT(logged(cases[i].line));
        EXPECT(g_dones == 1 && g_done_id == g_scan_id && g_done_status == -EIO && S.int_mask == 0);
        /* What the dead chip still says is not heard. */
        uint8_t f[64];
        uint16_t n = beacon(f, 9);
        hear(f, n, 1, 40);
        S.scanning = false;
        run();
        EXPECT(g_frames == 0 && g_dones == 1);
        S.nout = 0;
        unsigned loads = g_file_loads;
        if (cases[i].bit == INT_BIT_RF_KILL) {
            EXPECT(scan() == -EPERM && logged("the radio is switched off"));
            check_stopped();
            S.radio_off = false;
            loads++;
        }
        EXPECT(scan() == 0 && logged("starting the chip again") && g_bad == 0);
        /* The chip's memory is not read a second time: the init program runs once more, for the calibration. */
        EXPECT(g_file_loads == loads + 1 && S.starts[1] == 3 && S.starts[2] == 2 && g_addressed == 1);
        check_running();
        scan_end();
        run();
        EXPECT(g_dones == 2 && g_done_status == 0);
        teardown();
    }
    /* A scan whose command is never answered leaves a chip that runs; a chip that left the bus says nothing. */
    setup();
    EXPECT(probe() == 0 && scan() == 0);
    S.gone = true;
    S.msi_pending = true;
    deliver_irqs();
    S.gone = false;
    EXPECT(g_dones == 0 && g_bad == 0);
    scan_end();
    run();
    teardown();
}

/* Every allocation that probe makes, failing in turn; no MSI; no BAR; no place in the Wi-Fi layer: probe fails
 * with the errno, and nothing is left. */
static void test_probe_failures(void)
{
    for (long at = 1; at <= 56; at++) {
        setup();
        g_alloc_fail_at = at;
        int rc = probe();
        EXPECT(rc == (at <= 55 ? -ENOMEM : 0));
        if (rc == 0) {
            EXPECT(g_dma_allocs == 55);   /* 8 pieces, 16 of receive buffers, 31 rings */
            teardown();
            continue;
        }
        EXPECT(g_registered == 0 && g_pdev.dev.drvdata == NULL);
        check_nothing_held();
        iwm_module_shutdown();
    }
    for (long at = 1; at <= 3; at++) {
        setup();
        g_kmalloc_fail_at = at;
        EXPECT(probe() == -ENOMEM && g_registered == 0);
        check_nothing_held();
        iwm_module_shutdown();
    }
    for (unsigned what = 0; what < 3; what++) {
        setup();
        g_no_msi = what == 0;
        g_map_refused = what == 1;
        g_register_rc = what == 2 ? -ENOSPC : 0;
        EXPECT(probe() == (what == 0 ? -ENODEV : what == 1 ? -EIO : -ENOSPC));
        EXPECT(logged(what == 0 ? "no MSI (-19)" : what == 1 ? "cannot map BAR0" : "the Wi-Fi layer has no place"));
        check_nothing_held();
        iwm_module_shutdown();
    }
    /* The layer refusing the address is logged, and the chip scans all the same. */
    setup();
    g_address_rc = -ENOMEM;
    EXPECT(probe() == 0 && scan() == 0 && logged("no interface for the adapter (-12)"));
    check_running();
    EXPECT(g_addressed == 1);
    /* It is told again the next time the chip is started, until it takes the address: then no more. */
    for (int round = 0; round < 3; round++) {
        S.scanning = false;
        cause(INT_BIT_SW_ERR);
        run();
        g_address_rc = round == 0 ? -ENOMEM : 0;
        EXPECT(scan() == 0 && g_addressed == (round == 2 ? 3u : 2u + (unsigned)round));
        EXPECT(memcmp(g_address, g_mac, 6) == 0);
    }
    check_running();
    teardown();
}

/* Where OpenBSD's iwm(4) goes on, this driver does too: a set-up command whose answer is marked as failed, the two
 * answers iwm(4) does not wait for or does not look at, a first word in a layout that came after this driver, and a
 * frame whose packet does not count its status word. */
static void test_goes_on(void)
{
    static const struct { uint16_t mark, mute; unsigned alive; const char *line; } cases[] = {
        { CMD_SCD_QUEUE_CFG, 0, 2, "the firmware marked command 0x1d as failed; going on" },
        { CMD_BT_CONFIG, 0, 2, "the firmware marked command 0x9b as failed; going on" },
        { 0, CMD_SF_CFG, 2, "going on without that answer, as iwm(4) does" },
        { 0, CMD_THERMAL_MNG_BACKOFF, 2, "the thermal backoff was not set (-110)" },
        { 0, 0, 4, "the firmware's first word has 76 bytes, a layout not known here; the scheduler's memory is taken from the chip, 0x00a02800" },
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        setup();
        S.mark_cmd = cases[i].mark;
        S.mute_cmd = cases[i].mute;
        S.alive_version = cases[i].alive;
        EXPECT(probe() == 0);
        int rc = scan();
        EXPECT(rc == 0 && g_bad == 0 && logged(cases[i].line));
        if (rc != 0)
            fprintf(stderr, "iwm: going on, case %u gave %d\n", i, rc);
        check_running();
        scan_end();
        run();
        EXPECT(g_dones == 1 && g_done_status == 0);
        teardown();
    }
    setup();
    EXPECT(probe() == 0 && scan() == 0);
    uint8_t f[64];
    uint16_t n = beacon(f, 5);
    g_short_mpdu = true;
    hear(f, n, 11, 52);
    run();
    g_short_mpdu = false;
    EXPECT(g_frames == 1 && g_frame_len == n && memcmp(g_frame, f, n) == 0 && g_frame_channel == 11 && g_bad == 0);
    teardown();
}

/* The state a driver keeps with its DMA memory stays allocated for good: the test holds on to each, so that the
 * leak check counts none of them. */
static void *g_kept_state[4];
static unsigned g_kept_states;
static void keep_state(void) { g_kept_state[g_kept_states++ % 4] = g_pdev.dev.drvdata; }

/* The test's own clean-up of what the driver rightly kept. */
static void release_kept(void)
{
    for (unsigned i = 0; i < DMA_MAX; i++) {
        if (g_dma[i].va != NULL) {
            free(g_dma[i].va);
            g_dma[i].va = NULL;
            g_dma_live--;
        }
    }
    g_kmallocs = 0;
    g_maps = 0;   /* the registers stay mapped with it */
}

/* Removed while it scans: nothing goes up after the layer was told; a chip whose DMA does not stop keeps its
 * memory. */
static void test_remove(void)
{
    setup();
    EXPECT(probe() == 0 && scan() == 0);
    uint8_t f[64];
    uint16_t n = beacon(f, 3);
    hear(f, n, 1, 40);
    teardown();
    EXPECT(g_frames == 0 && g_dones == 0 && !g_dma_retained);

    /* The stop that could not see the DMA stopped was an earlier one: the chip died, the next scan stopped it
     * before starting it again, its channels did not go idle, and the start then failed (no firmware file). The
     * stop at removal finds the chip powered down and nothing to ask, and the memory is kept all the same. */
    setup();
    EXPECT(probe() == 0 && scan() == 0);
    S.tx_busy = true;
    S.scanning = false;
    cause(INT_BIT_SW_ERR);
    run();
    g_file_rc = -ENOENT;
    EXPECT(scan() == -ENOENT);
    S.tx_busy = false;
    keep_state();
    g_driver->remove(&g_pdev);
    EXPECT(g_unregistered == 1 && g_dma_retained && logged("retaining DMA memory") && g_bad == 0);
    release_kept();
    iwm_module_shutdown();
    /* Unless a later start set the DMA up again and its stop saw every channel idle. */
    setup();
    EXPECT(probe() == 0 && scan() == 0);
    S.tx_busy = true;
    S.scanning = false;
    cause(INT_BIT_SW_ERR);
    run();
    g_file_rc = -ENOENT;
    EXPECT(scan() == -ENOENT);
    S.tx_busy = false;
    g_file_rc = 0;
    EXPECT(scan() == 0);
    teardown();
    EXPECT(!g_dma_retained);

    setup();
    EXPECT(probe() == 0 && scan() == 0);
    S.tx_busy = true;
    keep_state();
    g_driver->remove(&g_pdev);
    EXPECT(g_unregistered == 1 && g_dma_retained && logged("retaining DMA memory"));
    EXPECT(g_dma_live == 55 && !S.msi_enabled && g_pdev.dev.drvdata == NULL && g_bad == 0);
    release_kept();
    iwm_module_shutdown();
}

static const struct host_test tests[] = {
    { "iwm: found and removed, never started", test_probe },
    { "iwm: the first scan starts the chip", test_first_scan },
    { "iwm: the receive ring wraps", test_ring_wraps },
    { "iwm: the firmware's and the machine's variants", test_variants },
    { "iwm: no firmware file", test_no_file },
    { "iwm: files that are refused", test_refused_files },
    { "iwm: failures while starting", test_start_failures },
    { "iwm: the chip dies", test_death },
    { "iwm: where iwm(4) goes on", test_goes_on },
    { "iwm: failures in probe", test_probe_failures },
    { "iwm: remove", test_remove },
};

int main(void)
{
    const char *real = getenv("COSMO_IWM_FIRMWARE");
    if (real != NULL && real[0] != '\0') {
        FILE *f = fopen(real, "rb");
        if (f == NULL) {
            perror(real);
            return 1;
        }
        g_file = malloc(4 << 20);
        g_file_len = fread(g_file, 1, 4 << 20, f);
        fclose(f);
        g_real_file = true;
        fprintf(stderr, "test_iwm: with the firmware file %s, %zu bytes\n", real, g_file_len);
    }
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
