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
 *          Copyright 2026 the 86Box contributors.
 */
#ifndef CPU_MEM_TIMING_H
#define CPU_MEM_TIMING_H

/* Set while the interpreter charges for cache misses and stores. */
extern int cpu_mem_timing;
/* The value of cycles the current instruction started with. */
extern int cpu_mem_ins_cycles;
extern uint32_t cpu_mem_code_line;
/* Set between cpu_mem_write() and cpu_mem_video_written() for video memory. */
extern int cpu_mem_video;

extern void cpu_mem_read(uint32_t addr);
extern void cpu_mem_write(uint32_t addr);
extern void cpu_mem_video_written(void);
extern void cpu_mem_code(uint32_t addr);
extern void cpu_mem_dma(void);

/* The time, in CPU cycles, inside an instruction of the interpreter. */
#define CPU_MEM_NOW() (tsc + (uint64_t) (int64_t) (cpu_mem_ins_cycles - cycles))

#endif /* CPU_MEM_TIMING_H */
