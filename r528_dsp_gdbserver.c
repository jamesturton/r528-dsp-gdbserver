/*
 * r528_dsp_gdbserver.c - GDB Remote Server for Allwinner R528 HiFi4 DSP
 *
 * Fixed version with proper target description for gdb-multiarch
 *
 * Build: gcc -O2 -o r528_dsp_gdbserver r528_dsp_gdbserver.c
 * Run:   sudo ./r528_dsp_gdbserver -p 3333
 *
 * Connect: 
 *   gdb-multiarch -ex "set arch xtensa" -ex "target remote :3333" firmware.elf
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <getopt.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <elf.h>

/*============================================================================
 * Hardware Definitions
 *============================================================================*/

#define R528_CCU_BASE           0x02001000
#define R528_DSP_CFG_BASE       0x01700000
#define R528_DSP_SRAM_BASE      0x00028000
#define R528_DSP_SRAM_SIZE      0x00018000

#define CCU_DSP_CLK_REG         0x0C00
#define CCU_DSP_BGR_REG         0x0C0C

#define OCD_BASE_OFFSET         0x400
#define OCD_DCRCLR              0x08
#define OCD_DCRSET              0x0C
#define OCD_DSR                 0x10
#define OCD_DDR                 0x14
#define OCD_DDREXEC             0x18
#define OCD_DIR0EXEC            0x1C
#define OCD_DIR0                0x20

#define DCR_ENABLEOCD           (1 << 0)
#define DCR_DEBUGINT            (1 << 1)

#define DSR_EXECDONE            (1 << 0)
#define DSR_EXECEXCEPTION       (1 << 1)
#define DSR_STOPPED             (1 << 4)

/* Xtensa Special Registers */
#define SR_LBEG                 0
#define SR_LEND                 1
#define SR_LCOUNT               2
#define SR_SAR                  3
#define SR_BR                   4
#define SR_LITBASE              5
#define SR_ACCLO                16
#define SR_ACCHI                17
#define SR_M0                   32
#define SR_M1                   33
#define SR_M2                   34
#define SR_M3                   35
#define SR_WINDOWBASE           72
#define SR_WINDOWSTART          73
#define SR_IBREAKENABLE         96
#define SR_IBREAKA0             128
#define SR_IBREAKA1             129
#define SR_DBREAKA0             144
#define SR_DBREAKA1             145
#define SR_DBREAKC0             160
#define SR_DBREAKC1             161
#define SR_EPC1                 177
#define SR_EPC6                 182
#define SR_EPS6                 198
#define SR_EXCSAVE6             214
#define SR_PS                   230
#define SR_EXCCAUSE             232
#define SR_DEBUGCAUSE           233
#define SR_CCOUNT               234
#define SR_ICOUNT               236
#define SR_ICOUNTLEVEL          237
#define SR_EXCVADDR             238

#define DEBUGCAUSE_ICOUNT       (1 << 0)
#define DEBUGCAUSE_IBREAK       (1 << 1)
#define DEBUGCAUSE_DBREAK       (1 << 2)
#define DEBUGCAUSE_BREAK        (1 << 3)
#define DEBUGCAUSE_BREAKN       (1 << 4)
#define DEBUGCAUSE_DEBUGINT     (1 << 5)

#define DBREAKC_LOADBREAK       (1 << 30)
#define DBREAKC_STOREBREAK      (1 << 31)

/*============================================================================
 * GDB Register Layout
 * 
 * This matches what gdb-multiarch expects for Xtensa.
 * The key is to NOT use qXfer:features:read if GDB doesn't support our XML.
 * Instead, we provide registers in the order GDB expects.
 *
 * Standard Xtensa GDB register order (for CALL0, no window):
 *   0:      pc
 *   1-16:   a0-a15  
 *   (older GDBs may expect more registers, we'll handle with 'x' for unavailable)
 *============================================================================*/

/* Simple register layout - PC + 16 address registers + some SRs */
#define REG_PC          0
#define REG_AR_BASE     1
#define REG_AR_COUNT    16
#define REG_AR_END      (REG_AR_BASE + REG_AR_COUNT)

/* Extended registers after AR */
#define REG_LBEG        17
#define REG_LEND        18  
#define REG_LCOUNT      19
#define REG_SAR         20
#define REG_WINDOWBASE  21
#define REG_WINDOWSTART 22
#define REG_CONFIGID0   23
#define REG_CONFIGID1   24
#define REG_PS          25
#define REG_THREADPTR   26
#define REG_BR          27
#define REG_SCOMPARE1   28
#define REG_ACCLO       29
#define REG_ACCHI       30
#define REG_M0          31
#define REG_M1          32
#define REG_M2          33
#define REG_M3          34
#define REG_EXPSTATE    35  /* Custom for some configs */

#define REG_F0          36  /* FP registers start (if present) */
#define REG_F15         51
#define REG_FCR         52
#define REG_FSR         53

/* Total registers we'll report (pad with 'x' for unavailable) */
#define NUM_REGS        54

/*============================================================================
 * Data Structures  
 *============================================================================*/

#define MAX_BREAKPOINTS 2
#define MAX_WATCHPOINTS 2

typedef struct {
    uint32_t addr;
    bool enabled;
} breakpoint_t;

typedef enum {
    WP_NONE = 0,
    WP_WRITE,
    WP_READ,
    WP_ACCESS,
} wp_type_t;

typedef struct {
    uint32_t addr;
    uint32_t size;
    wp_type_t type;
    bool enabled;
} watchpoint_t;

typedef struct {
    /* Hardware */
    volatile uint32_t *ccu;
    volatile uint32_t *dsp_cfg;
    volatile uint8_t *dsp_sram;
    int mem_fd;

    /* Register cache */
    uint32_t regs[NUM_REGS];
    bool regs_valid;

    /* Breakpoints/Watchpoints */
    breakpoint_t breakpoints[MAX_BREAKPOINTS];
    watchpoint_t watchpoints[MAX_WATCHPOINTS];

    /* Server */
    int server_socket;
    int client_socket;
    volatile bool running;
    bool target_halted;
    bool no_ack_mode;

    /* Config */
    int port;
    int verbose;
    bool dry_run;

    /* Firmware */
    uint32_t entry_point;
} server_t;

static server_t g_srv = {
    .port = 3333,
    .mem_fd = -1,
    .running = true,
    .entry_point = R528_DSP_SRAM_BASE,
};

/*============================================================================
 * Logging
 *============================================================================*/

#define LOG(level, ...) do { \
    if (g_srv.verbose >= level) { \
        printf(__VA_ARGS__); \
        fflush(stdout); \
    } \
} while(0)

#define LOG1(...) LOG(1, __VA_ARGS__)
#define LOG2(...) LOG(2, __VA_ARGS__)
#define LOG3(...) LOG(3, __VA_ARGS__)

/*============================================================================
 * Hardware Access
 *============================================================================*/

static volatile void *map_phys(off_t addr, size_t size)
{
    if (g_srv.mem_fd < 0) {
        g_srv.mem_fd = open("/dev/mem", O_RDWR | O_SYNC);
        if (g_srv.mem_fd < 0) {
            perror("open /dev/mem");
            return NULL;
        }
    }

    long pagesz = sysconf(_SC_PAGE_SIZE);
    off_t page = addr & ~(pagesz - 1);
    size_t offset = addr - page;

    void *m = mmap(NULL, size + offset, PROT_READ | PROT_WRITE, 
                   MAP_SHARED, g_srv.mem_fd, page);
    if (m == MAP_FAILED) {
        perror("mmap");
        return NULL;
    }

    return (volatile void *)((char *)m + offset);
}

static int hw_init(void)
{
    if (g_srv.dry_run) {
        LOG1("[DRY] Skip hardware init\n");
        return 0;
    }

    g_srv.ccu = map_phys(R528_CCU_BASE, 0x2000);
    if (!g_srv.ccu) return -1;

    g_srv.dsp_cfg = map_phys(R528_DSP_CFG_BASE, 0x1000);
    if (!g_srv.dsp_cfg) return -1;

    g_srv.dsp_sram = map_phys(R528_DSP_SRAM_BASE, R528_DSP_SRAM_SIZE);
    if (!g_srv.dsp_sram) return -1;

    printf("Hardware mapped:\n");
    printf("  DSP SRAM: 0x%08X (%d KB)\n", R528_DSP_SRAM_BASE, R528_DSP_SRAM_SIZE/1024);

    return 0;
}

/*============================================================================
 * OCD Access
 *============================================================================*/

static uint32_t ocd_read(uint32_t off)
{
    if (g_srv.dry_run) {
        if (off == OCD_DSR) return DSR_STOPPED | DSR_EXECDONE;
        return 0;
    }
    volatile uint32_t *r = (volatile uint32_t *)((char *)g_srv.dsp_cfg + OCD_BASE_OFFSET + off);
    return *r;
}

static void ocd_write(uint32_t off, uint32_t val)
{
    if (g_srv.dry_run) {
        LOG3("[DRY] OCD[%02X] = %08X\n", off, val);
        return;
    }
    volatile uint32_t *r = (volatile uint32_t *)((char *)g_srv.dsp_cfg + OCD_BASE_OFFSET + off);
    *r = val;
}

static int ocd_wait(int timeout_us)
{
    while (timeout_us > 0) {
        uint32_t dsr = ocd_read(OCD_DSR);
        if (dsr & DSR_EXECDONE) return 0;
        if (dsr & DSR_EXECEXCEPTION) return -1;
        usleep(10);
        timeout_us -= 10;
    }
    return -1;
}

static int ocd_exec(uint32_t insn)
{
    LOG3("EXEC %06X\n", insn);
    ocd_write(OCD_DIR0EXEC, insn);
    return ocd_wait(100000);
}

static int ocd_exec_read(uint32_t insn, uint32_t *val)
{
    if (ocd_exec(insn) < 0) return -1;
    *val = ocd_read(OCD_DDR);
    return 0;
}

static int ocd_write_exec(uint32_t val, uint32_t insn)
{
    ocd_write(OCD_DDR, val);
    return ocd_exec(insn);
}

/*============================================================================
 * Xtensa Instructions
 *============================================================================*/

static inline uint32_t XTENSA_RSR(int at, int sr) {
    return 0x030000 | ((sr & 0xFF) << 8) | ((at & 0xF) << 4);
}

static inline uint32_t XTENSA_WSR(int sr, int at) {
    return 0x130000 | ((sr & 0xFF) << 8) | ((at & 0xF) << 4);
}

static inline uint32_t XTENSA_SDR(int at) {
    return 0x100F00 | ((at & 0xF) << 4);
}

static inline uint32_t XTENSA_LDR(int at) {
    return 0x100E00 | ((at & 0xF) << 4);
}

static inline uint32_t XTENSA_OR(int r, int s, int t) {
    return 0x200000 | ((r & 0xF) << 12) | ((s & 0xF) << 8) | ((t & 0xF) << 4);
}

static inline uint32_t XTENSA_L32I(int at, int as, int imm8) {
    return 0x002002 | ((imm8 & 0xFF) << 16) | ((at & 0xF) << 4) | ((as & 0xF) << 8);
}

static inline uint32_t XTENSA_S32I(int at, int as, int imm8) {
    return 0x006002 | ((imm8 & 0xFF) << 16) | ((at & 0xF) << 4) | ((as & 0xF) << 8);
}

static inline uint32_t XTENSA_ISYNC(void) { return 0x002000; }
static inline uint32_t XTENSA_DSYNC(void) { return 0x002030; }

/*============================================================================
 * DSP Control
 *============================================================================*/

static void dsp_enable(void)
{
    if (g_srv.dry_run) return;

    volatile uint32_t *clk = (volatile uint32_t *)((char *)g_srv.ccu + CCU_DSP_CLK_REG);
    volatile uint32_t *bgr = (volatile uint32_t *)((char *)g_srv.ccu + CCU_DSP_BGR_REG);

    *clk |= (1 << 31);
    usleep(100);
    *bgr |= (1 << 0) | (1 << 16);
    usleep(1000);

    LOG1("DSP enabled\n");
}

static int dsp_halt(void)
{
    LOG2("Halt DSP\n");
    ocd_write(OCD_DCRSET, DCR_ENABLEOCD | DCR_DEBUGINT);

    for (int i = 0; i < 1000; i++) {
        if (ocd_read(OCD_DSR) & DSR_STOPPED) {
            g_srv.target_halted = true;
            g_srv.regs_valid = false;
            LOG2("DSP halted\n");
            return 0;
        }
        usleep(100);
    }
    LOG1("Halt timeout\n");
    return -1;
}

static void dsp_resume(void)
{
    LOG2("Resume DSP\n");
    g_srv.target_halted = false;
    g_srv.regs_valid = false;
    ocd_write(OCD_DCRCLR, DCR_DEBUGINT);
}

static int dsp_step(void)
{
    LOG2("Step\n");

    uint32_t saved_a3;
    ocd_exec_read(XTENSA_SDR(3), &saved_a3);

    ocd_write_exec(6, XTENSA_LDR(3));
    ocd_exec(XTENSA_WSR(SR_ICOUNTLEVEL, 3));

    ocd_write_exec(0xFFFFFFFE, XTENSA_LDR(3));
    ocd_exec(XTENSA_WSR(SR_ICOUNT, 3));

    ocd_write_exec(saved_a3, XTENSA_LDR(3));

    ocd_write(OCD_DCRCLR, DCR_DEBUGINT);

    usleep(100);
    for (int i = 0; i < 10000; i++) {
        if (ocd_read(OCD_DSR) & DSR_STOPPED) {
            g_srv.target_halted = true;
            g_srv.regs_valid = false;

            ocd_exec_read(XTENSA_SDR(3), &saved_a3);
            ocd_write_exec(0, XTENSA_LDR(3));
            ocd_exec(XTENSA_WSR(SR_ICOUNTLEVEL, 3));
            ocd_write_exec(saved_a3, XTENSA_LDR(3));

            return 0;
        }
        usleep(100);
    }
    return -1;
}

/*============================================================================
 * Register Access
 *============================================================================*/

static int read_sr(int sr, uint32_t *val)
{
    if (ocd_exec(XTENSA_RSR(3, sr)) < 0) return -1;
    return ocd_exec_read(XTENSA_SDR(3), val);
}

static int write_sr(int sr, uint32_t val)
{
    if (ocd_write_exec(val, XTENSA_LDR(3)) < 0) return -1;
    return ocd_exec(XTENSA_WSR(sr, 3));
}

static int read_ar(int r, uint32_t *val)
{
    if (r == 3) return ocd_exec_read(XTENSA_SDR(3), val);

    uint32_t saved;
    ocd_exec_read(XTENSA_SDR(3), &saved);
    ocd_exec(XTENSA_OR(3, r, r));
    ocd_exec_read(XTENSA_SDR(3), val);
    ocd_write_exec(saved, XTENSA_LDR(3));
    return 0;
}

static int write_ar(int r, uint32_t val)
{
    if (r == 3) return ocd_write_exec(val, XTENSA_LDR(3));

    uint32_t saved;
    ocd_exec_read(XTENSA_SDR(3), &saved);
    ocd_write_exec(val, XTENSA_LDR(3));
    ocd_exec(XTENSA_OR(r, 3, 3));
    ocd_write_exec(saved, XTENSA_LDR(3));
    return 0;
}

static int read_regs(void)
{
    if (g_srv.dry_run) {
        memset(g_srv.regs, 0, sizeof(g_srv.regs));
        g_srv.regs[REG_PC] = g_srv.entry_point;
        g_srv.regs[REG_AR_BASE + 1] = R528_DSP_SRAM_BASE + R528_DSP_SRAM_SIZE - 16;
        g_srv.regs_valid = true;
        return 0;
    }

    if (!g_srv.target_halted && dsp_halt() < 0) return -1;

    /* Save a3 */
    uint32_t saved_a3;
    ocd_exec_read(XTENSA_SDR(3), &saved_a3);

    /* PC = EPC6 */
    read_sr(SR_EPC6, &g_srv.regs[REG_PC]);

    /* a0-a15 */
    for (int i = 0; i < 16; i++) {
        read_ar(i, &g_srv.regs[REG_AR_BASE + i]);
    }
    g_srv.regs[REG_AR_BASE + 3] = saved_a3;

    /* Special regs */
    read_sr(SR_LBEG, &g_srv.regs[REG_LBEG]);
    read_sr(SR_LEND, &g_srv.regs[REG_LEND]);
    read_sr(SR_LCOUNT, &g_srv.regs[REG_LCOUNT]);
    read_sr(SR_SAR, &g_srv.regs[REG_SAR]);
    read_sr(SR_PS, &g_srv.regs[REG_PS]);
    read_sr(SR_WINDOWBASE, &g_srv.regs[REG_WINDOWBASE]);
    read_sr(SR_WINDOWSTART, &g_srv.regs[REG_WINDOWSTART]);

    /* Optional regs - set to 0 if not available */
    g_srv.regs[REG_CONFIGID0] = 0;
    g_srv.regs[REG_CONFIGID1] = 0;
    g_srv.regs[REG_THREADPTR] = 0;
    
    read_sr(SR_BR, &g_srv.regs[REG_BR]);
    g_srv.regs[REG_SCOMPARE1] = 0;
    read_sr(SR_ACCLO, &g_srv.regs[REG_ACCLO]);
    read_sr(SR_ACCHI, &g_srv.regs[REG_ACCHI]);
    read_sr(SR_M0, &g_srv.regs[REG_M0]);
    read_sr(SR_M1, &g_srv.regs[REG_M1]);
    read_sr(SR_M2, &g_srv.regs[REG_M2]);
    read_sr(SR_M3, &g_srv.regs[REG_M3]);
    g_srv.regs[REG_EXPSTATE] = 0;

    /* FP regs - mark as unavailable */
    for (int i = REG_F0; i <= REG_FSR; i++) {
        g_srv.regs[i] = 0;
    }

    g_srv.regs_valid = true;

    LOG2("PC=%08X a0=%08X a1=%08X\n", 
         g_srv.regs[REG_PC], g_srv.regs[REG_AR_BASE], g_srv.regs[REG_AR_BASE+1]);

    return 0;
}

/*============================================================================
 * Memory Access
 *============================================================================*/

static int mem_read(uint32_t addr, uint8_t *buf, size_t len)
{
    LOG3("Read %08X len %zu\n", addr, len);

    if (g_srv.dry_run) {
        memset(buf, 0, len);
        return 0;
    }

    /* Direct SRAM access */
    if (addr >= R528_DSP_SRAM_BASE && 
        addr + len <= R528_DSP_SRAM_BASE + R528_DSP_SRAM_SIZE) {
        memcpy(buf, (void *)(g_srv.dsp_sram + (addr - R528_DSP_SRAM_BASE)), len);
        return 0;
    }

    /* OCD access for other regions */
    if (!g_srv.target_halted && dsp_halt() < 0) return -1;

    uint32_t saved_a2, saved_a3;
    ocd_exec_read(XTENSA_SDR(2), &saved_a2);
    ocd_exec_read(XTENSA_SDR(3), &saved_a3);

    uint32_t base = addr & ~3;
    ocd_write_exec(base, XTENSA_LDR(2));

    size_t off = 0;
    while (off < len) {
        uint32_t waddr = (addr + off) & ~3;
        int boff = (addr + off) & 3;

        if (waddr >= base + 1024) {
            base = waddr;
            ocd_write_exec(base, XTENSA_LDR(2));
        }

        int imm8 = (waddr - base) >> 2;
        uint32_t word;
        ocd_exec(XTENSA_L32I(3, 2, imm8));
        ocd_exec_read(XTENSA_SDR(3), &word);

        while (boff < 4 && off < len) {
            buf[off++] = (word >> (boff * 8)) & 0xFF;
            boff++;
        }
    }

    ocd_write_exec(saved_a2, XTENSA_LDR(2));
    ocd_write_exec(saved_a3, XTENSA_LDR(3));

    return 0;
}

static int mem_write(uint32_t addr, const uint8_t *buf, size_t len)
{
    LOG3("Write %08X len %zu\n", addr, len);

    if (g_srv.dry_run) return 0;

    /* Direct SRAM access */
    if (addr >= R528_DSP_SRAM_BASE &&
        addr + len <= R528_DSP_SRAM_BASE + R528_DSP_SRAM_SIZE) {
        memcpy((void *)(g_srv.dsp_sram + (addr - R528_DSP_SRAM_BASE)), buf, len);
        return 0;
    }

    /* OCD access */
    if (!g_srv.target_halted && dsp_halt() < 0) return -1;

    uint32_t saved_a2, saved_a3;
    ocd_exec_read(XTENSA_SDR(2), &saved_a2);
    ocd_exec_read(XTENSA_SDR(3), &saved_a3);

    uint32_t base = addr & ~3;
    ocd_write_exec(base, XTENSA_LDR(2));

    size_t off = 0;
    while (off < len) {
        uint32_t waddr = (addr + off) & ~3;
        int boff = (addr + off) & 3;
        int bcount = 4 - boff;
        if (off + bcount > len) bcount = len - off;

        if (waddr >= base + 1024) {
            base = waddr;
            ocd_write_exec(base, XTENSA_LDR(2));
        }

        int imm8 = (waddr - base) >> 2;
        uint32_t word;

        if (boff != 0 || bcount != 4) {
            ocd_exec(XTENSA_L32I(3, 2, imm8));
            ocd_exec_read(XTENSA_SDR(3), &word);
        } else {
            word = 0;
        }

        for (int i = 0; i < bcount; i++) {
            int shift = (boff + i) * 8;
            word = (word & ~(0xFF << shift)) | (buf[off + i] << shift);
        }

        ocd_write_exec(word, XTENSA_LDR(3));
        ocd_exec(XTENSA_S32I(3, 2, imm8));

        off += bcount;
    }

    ocd_exec(XTENSA_DSYNC());
    ocd_exec(XTENSA_ISYNC());

    ocd_write_exec(saved_a2, XTENSA_LDR(2));
    ocd_write_exec(saved_a3, XTENSA_LDR(3));

    return 0;
}

/*============================================================================
 * Breakpoints & Watchpoints
 *============================================================================*/

static int bp_set(uint32_t addr)
{
    for (int i = 0; i < MAX_BREAKPOINTS; i++) {
        if (g_srv.breakpoints[i].enabled && g_srv.breakpoints[i].addr == addr)
            return 0;
    }
    for (int i = 0; i < MAX_BREAKPOINTS; i++) {
        if (!g_srv.breakpoints[i].enabled) {
            LOG2("BP %d @ %08X\n", i, addr);
            g_srv.breakpoints[i].addr = addr;
            g_srv.breakpoints[i].enabled = true;

            if (!g_srv.dry_run) {
                write_sr(SR_IBREAKA0 + i, addr);
                uint32_t en;
                read_sr(SR_IBREAKENABLE, &en);
                write_sr(SR_IBREAKENABLE, en | (1 << i));
            }
            return 0;
        }
    }
    return -1;
}

static int bp_clear(uint32_t addr)
{
    for (int i = 0; i < MAX_BREAKPOINTS; i++) {
        if (g_srv.breakpoints[i].enabled && g_srv.breakpoints[i].addr == addr) {
            LOG2("Clear BP %d\n", i);
            g_srv.breakpoints[i].enabled = false;

            if (!g_srv.dry_run) {
                uint32_t en;
                read_sr(SR_IBREAKENABLE, &en);
                write_sr(SR_IBREAKENABLE, en & ~(1 << i));
            }
            return 0;
        }
    }
    return -1;
}

static uint32_t wp_calc_ctrl(uint32_t size, wp_type_t type)
{
    uint32_t mask = 0x3F;
    if (size >= 2) mask = 0x3E;
    if (size >= 4) mask = 0x3C;
    if (size >= 8) mask = 0x38;
    if (size >= 16) mask = 0x30;
    if (size >= 32) mask = 0x20;
    if (size >= 64) mask = 0x00;

    uint32_t ctrl = mask;
    if (type == WP_READ || type == WP_ACCESS) ctrl |= DBREAKC_LOADBREAK;
    if (type == WP_WRITE || type == WP_ACCESS) ctrl |= DBREAKC_STOREBREAK;

    return ctrl;
}

static int wp_set(uint32_t addr, uint32_t size, wp_type_t type)
{
    for (int i = 0; i < MAX_WATCHPOINTS; i++) {
        if (!g_srv.watchpoints[i].enabled) {
            LOG2("WP %d @ %08X size %u type %d\n", i, addr, size, type);
            g_srv.watchpoints[i].addr = addr;
            g_srv.watchpoints[i].size = size;
            g_srv.watchpoints[i].type = type;
            g_srv.watchpoints[i].enabled = true;

            if (!g_srv.dry_run) {
                write_sr(SR_DBREAKA0 + i, addr);
                write_sr(SR_DBREAKC0 + i, wp_calc_ctrl(size, type));
            }
            return 0;
        }
    }
    return -1;
}

static int wp_clear(uint32_t addr)
{
    for (int i = 0; i < MAX_WATCHPOINTS; i++) {
        if (g_srv.watchpoints[i].enabled && g_srv.watchpoints[i].addr == addr) {
            LOG2("Clear WP %d\n", i);
            g_srv.watchpoints[i].enabled = false;

            if (!g_srv.dry_run) {
                write_sr(SR_DBREAKC0 + i, 0);
            }
            return 0;
        }
    }
    return -1;
}

/*============================================================================
 * Firmware Loading
 *============================================================================*/

static int load_elf(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror("fopen"); return -1; }

    Elf32_Ehdr ehdr;
    if (fread(&ehdr, sizeof(ehdr), 1, f) != 1) {
        fclose(f);
        return -1;
    }

    if (memcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0) {
        printf("Not ELF\n");
        fclose(f);
        return -1;
    }

    printf("Loading ELF, entry %08X\n", ehdr.e_entry);
    g_srv.entry_point = ehdr.e_entry;

    Elf32_Phdr *ph = malloc(ehdr.e_phnum * sizeof(Elf32_Phdr));
    fseek(f, ehdr.e_phoff, SEEK_SET);
    fread(ph, sizeof(Elf32_Phdr), ehdr.e_phnum, f);

    for (int i = 0; i < ehdr.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD || ph[i].p_memsz == 0) continue;

        printf("  Segment: %08X - %08X (%u bytes)\n",
               ph[i].p_paddr, ph[i].p_paddr + ph[i].p_memsz - 1, ph[i].p_memsz);

        uint8_t *seg = calloc(1, ph[i].p_memsz);
        if (ph[i].p_filesz > 0) {
            fseek(f, ph[i].p_offset, SEEK_SET);
            fread(seg, 1, ph[i].p_filesz, f);
        }

        mem_write(ph[i].p_paddr, seg, ph[i].p_memsz);
        free(seg);
    }

    free(ph);
    fclose(f);
    printf("Load complete\n");
    return 0;
}

static int load_bin(const char *path, uint32_t addr)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror("fopen"); return -1; }

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    printf("Loading binary %ld bytes to %08X\n", sz, addr);

    uint8_t *buf = malloc(sz);
    fread(buf, 1, sz, f);
    fclose(f);

    mem_write(addr, buf, sz);
    free(buf);

    g_srv.entry_point = addr;
    printf("Load complete\n");
    return 0;
}

static int load_fw(const char *path, uint32_t addr)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    uint8_t magic[4];
    fread(magic, 1, 4, f);
    fclose(f);

    if (memcmp(magic, ELFMAG, SELFMAG) == 0)
        return load_elf(path);
    return load_bin(path, addr);
}

/*============================================================================
 * GDB Protocol
 *============================================================================*/

static int hex2int(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex2bytes(const char *hex, uint8_t *buf, size_t max)
{
    size_t i = 0;
    while (*hex && i < max) {
        int hi = hex2int(*hex++);
        if (hi < 0 || !*hex) break;
        int lo = hex2int(*hex++);
        if (lo < 0) break;
        buf[i++] = (hi << 4) | lo;
    }
    return i;
}

static void bytes2hex(const uint8_t *buf, size_t len, char *hex)
{
    static const char tab[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        *hex++ = tab[(buf[i] >> 4) & 0xF];
        *hex++ = tab[buf[i] & 0xF];
    }
    *hex = '\0';
}

static uint8_t checksum(const char *d, size_t len)
{
    uint8_t s = 0;
    for (size_t i = 0; i < len; i++) s += d[i];
    return s;
}

static int gdb_send(const char *data)
{
    size_t len = strlen(data);
    char buf[65600];
    int n = snprintf(buf, sizeof(buf), "$%s#%02x", data, checksum(data, len));
    LOG3("TX: %s\n", buf);
    return write(g_srv.client_socket, buf, n) == n ? 0 : -1;
}

static int gdb_ok(void) { return gdb_send("OK"); }

static int gdb_err(int e)
{
    char buf[8];
    snprintf(buf, sizeof(buf), "E%02X", e);
    return gdb_send(buf);
}

static int gdb_stop(void)
{
    char buf[64];
    uint32_t dc = 0;
    if (!g_srv.dry_run) read_sr(SR_DEBUGCAUSE, &dc);

    if (dc & DEBUGCAUSE_DBREAK) {
        for (int i = 0; i < MAX_WATCHPOINTS; i++) {
            if (g_srv.watchpoints[i].enabled) {
                const char *type = "watch";
                if (g_srv.watchpoints[i].type == WP_READ) type = "rwatch";
                else if (g_srv.watchpoints[i].type == WP_ACCESS) type = "awatch";
                snprintf(buf, sizeof(buf), "T05%s:%08x;", type, g_srv.watchpoints[i].addr);
                return gdb_send(buf);
            }
        }
    }

    return gdb_send("T05");
}

static int gdb_recv(char *buf, size_t bufsz)
{
    int state = 0;
    size_t len = 0;
    char csum[3] = {0};

    while (1) {
        char c;
        if (read(g_srv.client_socket, &c, 1) != 1) return -1;

        switch (state) {
            case 0:
                if (c == '$') { state = 1; len = 0; }
                else if (c == '+' || c == '-') { }
                else if (c == 0x03) {
                    LOG2("Ctrl-C\n");
                    dsp_halt();
                    buf[0] = '\0';
                    return 0;
                }
                break;
            case 1:
                if (c == '#') state = 2;
                else if (c == '$') len = 0;
                else if (len < bufsz - 1) buf[len++] = c;
                break;
            case 2:
                csum[0] = c;
                state = 3;
                break;
            case 3:
                csum[1] = c;
                buf[len] = '\0';

                if (strtoul(csum, NULL, 16) != checksum(buf, len)) {
                    if (!g_srv.no_ack_mode) write(g_srv.client_socket, "-", 1);
                    state = 0;
                    continue;
                }

                if (!g_srv.no_ack_mode) write(g_srv.client_socket, "+", 1);
                LOG3("RX: $%s#%s\n", buf, csum);
                return len;
        }
    }
}

/*============================================================================
 * GDB Packet Handlers
 *============================================================================*/

static int handle_q(const char *data)
{
    if (strncmp(data, "Supported", 9) == 0) {
        /* Don't advertise qXfer:features to avoid XML issues */
        return gdb_send("PacketSize=8000;QStartNoAckMode+;hwbreak+");
    }

    if (strcmp(data, "Attached") == 0) return gdb_send("1");
    if (strcmp(data, "C") == 0) return gdb_send("QC1");
    if (strcmp(data, "fThreadInfo") == 0) return gdb_send("m1");
    if (strcmp(data, "sThreadInfo") == 0) return gdb_send("l");
    if (strcmp(data, "Offsets") == 0) return gdb_send("");

    if (strncmp(data, "Rcmd,", 5) == 0) {
        char cmd[256];
        int len = hex2bytes(data + 5, (uint8_t *)cmd, sizeof(cmd) - 1);
        cmd[len] = '\0';
        LOG1("Monitor: %s\n", cmd);

        char resp[1024], hex[2048];

        if (strcmp(cmd, "reset") == 0) {
            if (!g_srv.dry_run) {
                volatile uint32_t *bgr = (volatile uint32_t *)((char *)g_srv.ccu + CCU_DSP_BGR_REG);
                *bgr &= ~(1 << 16);
                usleep(1000);
                *bgr |= (1 << 16);
                usleep(1000);
            }
            dsp_halt();
            snprintf(resp, sizeof(resp), "DSP reset\n");
        }
        else if (strcmp(cmd, "halt") == 0) {
            dsp_halt();
            snprintf(resp, sizeof(resp), "DSP halted\n");
        }
        else if (strncmp(cmd, "load ", 5) == 0) {
            char *arg = cmd + 5;
            char *sp = strchr(arg, ' ');
            uint32_t addr = R528_DSP_SRAM_BASE;
            if (sp) { *sp = 0; addr = strtoul(sp + 1, NULL, 0); }

            dsp_halt();
            if (load_fw(arg, addr) == 0)
                snprintf(resp, sizeof(resp), "Loaded, entry=%08X\n", g_srv.entry_point);
            else
                snprintf(resp, sizeof(resp), "Load failed\n");
        }
        else if (strcmp(cmd, "regs") == 0) {
            read_regs();
            snprintf(resp, sizeof(resp),
                     "PC=%08X PS=%08X\n"
                     "a0=%08X a1=%08X a2=%08X a3=%08X\n"
                     "a4=%08X a5=%08X a6=%08X a7=%08X\n",
                     g_srv.regs[REG_PC], g_srv.regs[REG_PS],
                     g_srv.regs[REG_AR_BASE+0], g_srv.regs[REG_AR_BASE+1],
                     g_srv.regs[REG_AR_BASE+2], g_srv.regs[REG_AR_BASE+3],
                     g_srv.regs[REG_AR_BASE+4], g_srv.regs[REG_AR_BASE+5],
                     g_srv.regs[REG_AR_BASE+6], g_srv.regs[REG_AR_BASE+7]);
        }
        else if (strncmp(cmd, "setpc ", 6) == 0) {
            uint32_t pc = strtoul(cmd + 6, NULL, 0);
            write_sr(SR_EPC6, pc);
            g_srv.regs[REG_PC] = pc;
            snprintf(resp, sizeof(resp), "PC=%08X\n", pc);
        }
        else {
            snprintf(resp, sizeof(resp), 
                     "Commands: reset halt load regs setpc\n");
        }

        bytes2hex((uint8_t *)resp, strlen(resp), hex);
        return gdb_send(hex);
    }

    return gdb_send("");
}

static int handle_Q(const char *data)
{
    if (strcmp(data, "StartNoAckMode") == 0) {
        g_srv.no_ack_mode = true;
        return gdb_ok();
    }
    return gdb_send("");
}

static int handle_g(void)
{
    if (read_regs() < 0) return gdb_err(1);

    char buf[NUM_REGS * 8 + 1];
    char *p = buf;

    for (int i = 0; i < NUM_REGS; i++) {
        uint32_t v = g_srv.regs[i];
        sprintf(p, "%02x%02x%02x%02x", v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, (v >> 24) & 0xFF);
        p += 8;
    }

    return gdb_send(buf);
}

static int handle_G(const char *data)
{
    const char *p = data;
    for (int i = 0; i < NUM_REGS && *p; i++) {
        uint32_t v = 0;
        for (int j = 0; j < 4 && *p; j++) {
            int hi = hex2int(*p++);
            int lo = *p ? hex2int(*p++) : 0;
            if (hi >= 0 && lo >= 0) v |= ((hi << 4) | lo) << (j * 8);
        }
        g_srv.regs[i] = v;
    }

    /* Write key regs back */
    write_sr(SR_EPC6, g_srv.regs[REG_PC]);
    for (int i = 0; i < 16; i++)
        write_ar(i, g_srv.regs[REG_AR_BASE + i]);
    write_sr(SR_PS, g_srv.regs[REG_PS]);

    return gdb_ok();
}

static int handle_p(const char *data)
{
    int r = strtoul(data, NULL, 16);

    if (!g_srv.regs_valid && read_regs() < 0) return gdb_err(1);

    if (r >= NUM_REGS) return gdb_send("xxxxxxxx");

    uint32_t v = g_srv.regs[r];
    char buf[9];
    sprintf(buf, "%02x%02x%02x%02x", v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, (v >> 24) & 0xFF);
    return gdb_send(buf);
}

static int handle_P(const char *data)
{
    char *eq = strchr(data, '=');
    if (!eq) return gdb_err(1);

    int r = strtoul(data, NULL, 16);
    if (r >= NUM_REGS) return gdb_err(1);

    uint32_t v = 0;
    const char *p = eq + 1;
    for (int j = 0; j < 4 && *p; j++) {
        int hi = hex2int(*p++);
        int lo = *p ? hex2int(*p++) : 0;
        if (hi >= 0 && lo >= 0) v |= ((hi << 4) | lo) << (j * 8);
    }

    g_srv.regs[r] = v;

    if (r == REG_PC) write_sr(SR_EPC6, v);
    else if (r >= REG_AR_BASE && r < REG_AR_END) write_ar(r - REG_AR_BASE, v);
    else if (r == REG_PS) write_sr(SR_PS, v);

    return gdb_ok();
}

static int handle_m(const char *data)
{
    uint32_t addr, len;
    if (sscanf(data, "%x,%x", &addr, &len) != 2) return gdb_err(1);

    if (len > 8192) len = 8192;

    uint8_t *buf = malloc(len);
    if (mem_read(addr, buf, len) < 0) { free(buf); return gdb_err(1); }

    char *hex = malloc(len * 2 + 1);
    bytes2hex(buf, len, hex);
    int ret = gdb_send(hex);

    free(hex);
    free(buf);
    return ret;
}

static int handle_M(const char *data)
{
    uint32_t addr, len;
    const char *colon = strchr(data, ':');
    if (!colon || sscanf(data, "%x,%x", &addr, &len) != 2) return gdb_err(1);

    uint8_t *buf = malloc(len);
    hex2bytes(colon + 1, buf, len);

    int ret = mem_write(addr, buf, len) < 0 ? gdb_err(1) : gdb_ok();
    free(buf);
    return ret;
}

static int handle_X(const char *data, size_t pktlen)
{
    uint32_t addr, len;
    const char *colon = strchr(data, ':');
    if (!colon || sscanf(data, "%x,%x", &addr, &len) != 2) return gdb_err(1);

    const uint8_t *src = (const uint8_t *)(colon + 1);
    size_t srclen = pktlen - (colon + 1 - data);

    uint8_t *buf = malloc(len);
    size_t di = 0;
    for (size_t si = 0; si < srclen && di < len; si++) {
        if (src[si] == 0x7d && si + 1 < srclen) {
            buf[di++] = src[++si] ^ 0x20;
        } else {
            buf[di++] = src[si];
        }
    }

    int ret = mem_write(addr, buf, di) < 0 ? gdb_err(1) : gdb_ok();
    free(buf);
    return ret;
}

static int handle_c(const char *data)
{
    if (*data) write_sr(SR_EPC6, strtoul(data, NULL, 16));

    dsp_resume();

    while (g_srv.running) {
        uint32_t dsr = ocd_read(OCD_DSR);
        if (dsr & DSR_STOPPED) {
            g_srv.target_halted = true;
            g_srv.regs_valid = false;
            return gdb_stop();
        }

        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(g_srv.client_socket, &fds);
        struct timeval tv = {0, 10000};

        if (select(g_srv.client_socket + 1, &fds, NULL, NULL, &tv) > 0) {
            char c;
            if (read(g_srv.client_socket, &c, 1) == 1 && c == 0x03) {
                dsp_halt();
                return gdb_stop();
            }
        }
    }
    return 0;
}

static int handle_s(const char *data)
{
    if (*data) write_sr(SR_EPC6, strtoul(data, NULL, 16));
    return dsp_step() < 0 ? gdb_err(1) : gdb_stop();
}

static int handle_Z(const char *data)
{
    int type;
    uint32_t addr, kind;
    if (sscanf(data, "%d,%x,%x", &type, &addr, &kind) != 3) return gdb_err(1);

    switch (type) {
        case 0: case 1: return bp_set(addr) < 0 ? gdb_err(1) : gdb_ok();
        case 2: return wp_set(addr, kind, WP_WRITE) < 0 ? gdb_err(1) : gdb_ok();
        case 3: return wp_set(addr, kind, WP_READ) < 0 ? gdb_err(1) : gdb_ok();
        case 4: return wp_set(addr, kind, WP_ACCESS) < 0 ? gdb_err(1) : gdb_ok();
        default: return gdb_send("");
    }
}

static int handle_z(const char *data)
{
    int type;
    uint32_t addr, kind;
    if (sscanf(data, "%d,%x,%x", &type, &addr, &kind) != 3) return gdb_err(1);

    switch (type) {
        case 0: case 1: return bp_clear(addr) < 0 ? gdb_err(1) : gdb_ok();
        case 2: case 3: case 4: return wp_clear(addr) < 0 ? gdb_err(1) : gdb_ok();
        default: return gdb_send("");
    }
}

static int handle_v(const char *data)
{
    if (strcmp(data, "Cont?") == 0) return gdb_send("vCont;c;s;t");

    if (strncmp(data, "Cont;", 5) == 0) {
        char act = data[5];
        if (act == 'c') return handle_c("");
        if (act == 's') return handle_s("");
        if (act == 't') { dsp_halt(); return gdb_stop(); }
    }

    return gdb_send("");
}

static int handle_pkt(char *pkt, size_t len)
{
    if (len == 0) return gdb_stop();

    char cmd = pkt[0];
    char *data = pkt + 1;

    switch (cmd) {
        case '?': return gdb_stop();
        case 'g': return handle_g();
        case 'G': return handle_G(data);
        case 'p': return handle_p(data);
        case 'P': return handle_P(data);
        case 'm': return handle_m(data);
        case 'M': return handle_M(data);
        case 'X': return handle_X(data, len - 1);
        case 'c': return handle_c(data);
        case 's': return handle_s(data);
        case 'Z': return handle_Z(data);
        case 'z': return handle_z(data);
        case 'q': return handle_q(data);
        case 'Q': return handle_Q(data);
        case 'H': return gdb_ok();
        case 'T': return gdb_ok();
        case 'k': dsp_halt(); return -1;
        case 'D': dsp_resume(); return gdb_ok();
        case 'v': return handle_v(data);
        default: LOG2("Unknown: %c\n", cmd); return gdb_send("");
    }
}

/*============================================================================
 * Server
 *============================================================================*/

static int create_srv(int port)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) { perror("socket"); return -1; }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = INADDR_ANY,
    };

    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); close(sock); return -1;
    }

    if (listen(sock, 1) < 0) {
        perror("listen"); close(sock); return -1;
    }

    return sock;
}

static void handle_client(void)
{
    char pkt[65536];

    printf("GDB connected\n");

    dsp_enable();
    dsp_halt();
    g_srv.no_ack_mode = false;

    while (g_srv.running) {
        int len = gdb_recv(pkt, sizeof(pkt));
        if (len < 0) break;
        if (handle_pkt(pkt, len) < 0) break;
    }

    printf("GDB disconnected\n");
}

static void run_srv(void)
{
    g_srv.server_socket = create_srv(g_srv.port);
    if (g_srv.server_socket < 0) return;

    printf("Listening on port %d\n", g_srv.port);
    printf("\nConnect with:\n");
    printf("  gdb-multiarch -ex \"set arch xtensa\" -ex \"target remote :%d\" firmware.elf\n\n", g_srv.port);

    while (g_srv.running) {
        struct sockaddr_in ca;
        socklen_t cl = sizeof(ca);
        g_srv.client_socket = accept(g_srv.server_socket, (struct sockaddr *)&ca, &cl);
        if (g_srv.client_socket < 0) { if (g_srv.running) perror("accept"); continue; }

        int opt = 1;
        setsockopt(g_srv.client_socket, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

        handle_client();
        close(g_srv.client_socket);
        g_srv.client_socket = -1;
    }

    close(g_srv.server_socket);
}

static void sighandler(int sig) { (void)sig; g_srv.running = false; }

/*============================================================================
 * Main
 *============================================================================*/

static void usage(const char *prog)
{
    printf("Usage: %s [OPTIONS] [firmware.elf]\n\n", prog);
    printf("Options:\n");
    printf("  -p, --port PORT    TCP port (default: 3333)\n");
    printf("  -l, --load FILE    Load firmware on startup\n");
    printf("  -a, --addr ADDR    Load address for binary (default: 0x%X)\n", R528_DSP_SRAM_BASE);
    printf("  -v, --verbose      Verbose output\n");
    printf("  -n, --dry-run      Test without hardware\n");
    printf("  -h, --help         Show help\n\n");
    printf("Connect:\n");
    printf("  gdb-multiarch -ex \"set arch xtensa\" -ex \"target remote :%d\"\n", g_srv.port);
}

static struct option opts[] = {
    {"port", required_argument, 0, 'p'},
    {"load", required_argument, 0, 'l'},
    {"addr", required_argument, 0, 'a'},
    {"verbose", no_argument, 0, 'v'},
    {"dry-run", no_argument, 0, 'n'},
    {"help", no_argument, 0, 'h'},
    {0, 0, 0, 0}
};

int main(int argc, char *argv[])
{
    int opt;
    const char *fw = NULL;
    uint32_t addr = R528_DSP_SRAM_BASE;

    while ((opt = getopt_long(argc, argv, "p:l:a:vnh", opts, NULL)) != -1) {
        switch (opt) {
            case 'p': g_srv.port = atoi(optarg); break;
            case 'l': fw = optarg; break;
            case 'a': addr = strtoul(optarg, NULL, 0); break;
            case 'v': g_srv.verbose++; break;
            case 'n': g_srv.dry_run = true; break;
            case 'h': usage(argv[0]); return 0;
            default: usage(argv[0]); return 1;
        }
    }

    if (optind < argc && !fw) fw = argv[optind];

    printf("R528 HiFi4 DSP GDB Server\n");
    printf("=========================\n");

    signal(SIGINT, sighandler);
    signal(SIGTERM, sighandler);

    if (hw_init() < 0) return 1;

    if (fw) {
        dsp_enable();
        dsp_halt();
        load_fw(fw, addr);
    }

    run_srv();

    printf("Goodbye\n");
    return 0;
}