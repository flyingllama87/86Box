/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          Timing of the Cx486DX's cache, write buffer and DRAM.
 *
 *          The interpreter's own timings are those of a cache hit. For a
 *          chipset that tells its DRAM timing (cpu_mem_set_dram()), this adds
 *          the rest: the 8 KB, four-way, 16 bytes a line, write-through cache
 *          of the ST486DX/Cx486DX, which takes in lines on reads only; the
 *          posted writes, which the CPU only waits for when the buffer is
 *          full or a line has to be read; and page mode DRAM with one row open
 *          in each block. Only the tags are kept: the data is always that of
 *          memory.
 *
 *          The organization of the cache and the eight write buffers are from
 *          SGS-Thomson's ST486DX core data sheet. The point of a line fill at
 *          which the CPU goes on and the cost of refresh and of a DMA transfer
 *          were measured on a Cx486DX2-66 with a CS4031.
 *
 *          Copyright 2026 the 86Box contributors.
 */
#include <stdint.h>
#include <string.h>

#include <86box/86box.h>
#include "cpu.h"
#include <86box/mem.h>
#include <86box/timer.h>
#include "mem_timing.h"

#define L1_SETS        128
#define L1_WAYS        4
#define L1_LINE_SHIFT  4
#define L1_NONE        0xffffffff

#define WRITE_BUFFERS  8
#define FILL_RESUME    5    /* T states of a line fill the CPU waits for */
#define REFRESH_CLOCKS 13   /* T states a refresh takes the bus for */
#define REFRESH_PERIOD 15.6 /* us */
#define DMA_HOLD       1.5  /* us a transfer of the 8237 takes the bus for */

#define DRAM_BLOCKS    8
#define DRAM_ROW_SHIFT 12   /* 1M deep, 32 bits wide: 1024 columns */

int      cpu_mem_timing;
int      cpu_mem_ins_cycles;
uint32_t cpu_mem_code_line = L1_NONE;
int      cpu_mem_video;

static int video_cycles; /* cycles before a write to video memory */

static struct {
    int      set;      /* by the chipset */
    int      read;     /* T states: a line from an open row */
    int      write;    /* a store to an open row */
    int      read_row; /* added when another row is open */
    int      write_row;
    int      block_shift;
} dram;

static uint32_t l1_tag[L1_SETS][L1_WAYS]; /* the most recently used first */
static uint32_t open_row[DRAM_BLOCKS];
static uint64_t bus_free;
static uint64_t next_refresh;
static int      clk;     /* CPU cycles in a T state */
static uint32_t refresh; /* CPU cycles between refreshes */
static uint32_t dma_hold; /* CPU cycles */

static void
cpu_mem_flush(void)
{
    memset(l1_tag, 0xff, sizeof(l1_tag));
    memset(open_row, 0xff, sizeof(open_row));
    cpu_mem_code_line = L1_NONE;
    bus_free = next_refresh = 0;
}

/* Called when the CPU, its cache or the DRAM timing changes. */
void
cpu_mem_timing_update(void)
{
    const int on = dram.set && (cpu_s != NULL) && (cpu_s->cpu_type == CPU_Cx486DX) &&
                   !cpu_use_dynarec && cpu_cache_int_enabled;

    clk = (int) (cpu_dmulti + 0.5);
    if (clk < 1)
        clk = 1;
    if (cpu_s != NULL) {
        refresh  = (uint32_t) (REFRESH_PERIOD * cpu_s->rspeed / 1000000.0);
        dma_hold = (uint32_t) (DMA_HOLD * cpu_s->rspeed / 1000000.0);
    }
    if (on != cpu_mem_timing)
        cpu_mem_flush();
    cpu_mem_timing = on;
}

/* The chipset's DRAM timing in T states: a line from an open row, a store to an
   open row, and what each takes longer when another row is open. 0 for a chipset
   that does not say. */
void
cpu_mem_set_dram(int read, int write, int read_row, int write_row)
{
    dram.set         = !!read;
    dram.read        = read;
    dram.write       = write;
    dram.read_row    = read_row;
    dram.write_row   = write_row;
    dram.block_shift = (mem_size >= 4096) ? 22 : 20;
    cpu_mem_timing_update();
}

static __inline int
cpu_mem_is_dram(uint32_t addr)
{
    return ((addr < 0xa0000) || (addr > 0xbffff)) && ((addr >> 10) < mem_size);
}

/* Video memory is not cached. The card charges for its own cycle, after this. */
static __inline int
cpu_mem_is_video(uint32_t addr)
{
    return (addr >= 0xa0000) && (addr <= 0xbffff);
}

static __inline uint64_t
cpu_mem_bus_wait(uint64_t now)
{
    return ((bus_free > now) && ((bus_free - now) < 4096)) ? bus_free : now;
}

/* When a cycle that could start now does, behind the earlier ones and refresh.
   The TSC may have been set back. */
static __inline uint64_t
cpu_mem_start(uint64_t now)
{
    uint64_t start = cpu_mem_bus_wait(now);

    if ((start >= next_refresh) || ((next_refresh - start) > 1000000)) {
        /* Only one is made up for after a pause: the others were hidden. */
        if ((start - next_refresh) < 256)
            start += REFRESH_CLOCKS * clk;
        next_refresh = start + refresh;
        memset(open_row, 0xff, sizeof(open_row));
    }

    return start;
}

static __inline int
cpu_mem_row(uint32_t addr, int extra)
{
    const int      block = (addr >> dram.block_shift) & (DRAM_BLOCKS - 1);
    const uint32_t row   = addr >> DRAM_ROW_SHIFT;

    if (open_row[block] == row)
        return 0;
    open_row[block] = row;
    return extra;
}

/* Looks a line up and makes it the most recently used. */
static __inline int
cpu_mem_hit(uint32_t line, int allocate)
{
    uint32_t *tag = l1_tag[line & (L1_SETS - 1)];
    int       way;

    if (tag[0] == line)
        return 1;
    for (way = 1; way < L1_WAYS; way++) {
        if (tag[way] == line)
            break;
    }
    if ((way == L1_WAYS) && !allocate)
        return 0;
    memmove(&tag[1], &tag[0], ((way == L1_WAYS) ? (L1_WAYS - 1) : way) * sizeof(uint32_t));
    tag[0] = line;
    return way < L1_WAYS;
}

void
cpu_mem_read(uint32_t addr)
{
    uint64_t now;
    uint64_t start;

    if (!cpu_mem_is_dram(addr)) {
        if (cpu_mem_is_video(addr)) {
            now = CPU_MEM_NOW();
            cycles -= (int) (cpu_mem_bus_wait(now) - now);
        }
        return;
    }
    if (cpu_mem_hit(addr >> L1_LINE_SHIFT, 1))
        return;

    now      = CPU_MEM_NOW();
    start    = cpu_mem_start(now) + (cpu_mem_row(addr, dram.read_row) * clk);
    bus_free = start + (dram.read * clk);
    cycles -= (int) (start + (FILL_RESUME * clk) - now);
}

void
cpu_mem_write(uint32_t addr)
{
    uint64_t now;
    uint64_t limit;

    if (!cpu_mem_is_dram(addr)) {
        if (cpu_mem_is_video(addr)) {
            cpu_mem_video = 1;
            video_cycles  = cycles;
        }
        return;
    }

    cpu_mem_hit(addr >> L1_LINE_SHIFT, 0);

    now      = CPU_MEM_NOW();
    bus_free = cpu_mem_start(now) + ((dram.write + cpu_mem_row(addr, dram.write_row)) * clk);
    limit    = now + (WRITE_BUFFERS * dram.write * clk);
    if (bus_free > limit)
        cycles -= (int) (bus_free - limit);
}

/* Posts the write the card has just charged the CPU for. */
void
cpu_mem_video_written(void)
{
    const int cost = video_cycles - cycles;
    uint64_t  now;
    uint64_t  limit;

    cpu_mem_video = 0;
    if (cost <= 0)
        return;

    cycles   = video_cycles;
    now      = CPU_MEM_NOW();
    bus_free = cpu_mem_bus_wait(now) + cost;
    limit    = now + (WRITE_BUFFERS * cost);
    if (bus_free > limit)
        cycles -= (int) (bus_free - limit);
}

/* The DMA controller has the bus for one transfer. The CPU goes on until it needs it. */
void
cpu_mem_dma(void)
{
    if (cpu_mem_timing)
        bus_free = cpu_mem_bus_wait(CPU_MEM_NOW()) + dma_hold;
}

/* Called when execution gets to another line. */
void
cpu_mem_code(uint32_t addr)
{
    cpu_mem_code_line = addr >> L1_LINE_SHIFT;
    cpu_mem_read(addr);
}
