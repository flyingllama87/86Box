/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          The integer instructions of the Cx486S and Cx486DX in the 486
 *          timing model.
 *
 *          Those of the Cx486S are from table 6-16 of the Cx486SLC and
 *          Cx486DLC data sheets. Those of the Cx486DX were measured on a
 *          Cx486DX2-66. An i486DX must not take any of them.
 *
 *          Runs headless. No VM, no hardware.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include <86box/86box.h>
#include "cpu.h"
#include <86box/mem.h>
#include <86box/plat_unused.h>
#include "codegen.h"
#include "codegen_ops.h"
#include "codegen_timing_common.h"

/* What the models reach outside themselves */
int codegen_block_cycles = 0;

int timing_rr  = 1;
int timing_rm  = 2;
int timing_mr  = 3;
int timing_mm  = 3;
int timing_int = 4;
int timing_bnt = 1;
int timing_lock = 0;

cpu_state_t cpu_state;
uint32_t    pccache;
uint8_t    *pccache2;
uint16_t    cpu_cur_status = 0;

static CPU harness_cpu;
CPU       *cpu_s = &harness_cpu;

int codegen_timing_peek      = 0;
int mem_a20_reset_line       = 0;
int mem_a20_reset_line_fetch = 0;

static uint8_t code[4096];

void
fatal(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    exit(2);
}

int
cpu_has_feature(UNUSED(int feature))
{
    return 0;
}

uint8_t *
getpccache(UNUSED(uint32_t a))
{
    return code;
}

uint8_t
readmembl_nh(UNUSED(uint32_t addr))
{
    return 0;
}

uint8_t
codegen_peekb(UNUSED(uint32_t addr))
{
    return 0;
}

/* 32-bit code; the processor reads op first, then fetchdat from the next byte */
static const struct {
    const char *name;
    uint8_t     prefix; /* 0 for none */
    uint8_t     op;
    uint32_t    fetchdat;
    int         clocks[3]; /* Cx486DX, Cx486S and i486DX */
} rows[] = {
    { "ADD EAX,EDX",            0x00, 0x01, 0xd0,       { 1, 1, 1 }    },
    { "MOV EAX,[EBX]",          0x00, 0x8b, 0x03,       { 2, 2, 1 }    },
    { "MOV EAX,[EBX+EDI*4]",    0x00, 0x8b, 0xbb04,     { 3, 2, 1 }    },
    { "MOV EAX,[ESP]",          0x00, 0x8b, 0x2404,     { 2, 2, 1 }    },
    { "MOV [EBX],EAX",          0x00, 0x89, 0x03,       { 3, 1, 1 }    },
    { "MOV EAX,1234567",        0x00, 0xb8, 1234567,    { 2, 1, 1 }    },
    { "ADD EAX,1234567",        0x00, 0x05, 1234567,    { 2, 1, 1 }    },
    { "LEA EAX,[EDX+4]",        0x00, 0x8d, 0x0442,     { 2, 1, 1 }    },
    { "LEA EAX,[EDX+ESI*4+4]",  0x00, 0x8d, 0x04b244,   { 3, 1, 1 }    },
    { "IMUL EAX,EDX",           0x0f, 0xaf, 0xc2,       { 7, 7, 30 }   },
    { "IMUL EAX,[EBX]",         0x0f, 0xaf, 0x03,       { 9, 9, 30 }   },
    { "IMUL EAX,EDX,1000",      0x00, 0x69, 0x03e8c2,   { 7, 7, 25 }   },
    { "MUL ESI",                0x00, 0xf7, 0xe6,       { 7, 7, 21 }   },
    { "MUL AH",                 0x00, 0xf6, 0xe4,       { 3, 3, 13 }   },
    { "DIV ESI",                0x00, 0xf7, 0xf6,       { 38, 40, 40 } },
    { "IDIV ESI",               0x00, 0xf7, 0xfe,       { 38, 43, 43 } },
    { "SHL EAX,1",              0x00, 0xd1, 0xe0,       { 1, 3, 3 }    },
    { "SAR EAX,16",             0x00, 0xc1, 0x10f8,     { 1, 3, 3 }    },
    { "SHL EAX,CL",             0x00, 0xd3, 0xe0,       { 2, 3, 3 }    },
    { "ROL EAX,8",              0x00, 0xc1, 0x08c0,     { 2, 3, 3 }    },
    { "RCL EAX,1",              0x00, 0xd1, 0xd0,       { 6, 9, 9 }    },
    { "SHLD EAX,EDX,16",        0x0f, 0xa4, 0x10d0,     { 2, 3, 3 }    },
    { "SHRD EAX,EDX,16",        0x0f, 0xac, 0x10d0,     { 3, 3, 3 }    },
    { "MOVZX EAX,DL",           0x0f, 0xb6, 0xc2,       { 2, 3, 3 }    },
    { "MOVSX EAX,WORD [EBX]",   0x0f, 0xbf, 0x03,       { 3, 3, 3 }    },
    { "SETC AL",                0x0f, 0x92, 0xc0,       { 2, 3, 3 }    },
    { "BT EAX,5",               0x0f, 0xba, 0x05e0,     { 3, 6, 6 }    },
    { "BTS EAX,5",              0x0f, 0xba, 0x05e8,     { 4, 6, 6 }    },
    { "BSWAP EAX",              0x0f, 0xc8, 0x00,       { 5, 1, 1 }    },
    { "XADD EAX,EDX",           0x0f, 0xc1, 0xd0,       { 5, 4, 4 }    },
    { "CMPXCHG EDX,EAX",        0x0f, 0xb1, 0xc2,       { 4, 10, 10 }  },
    { "POP EAX",                0x00, 0x58, 0x00,       { 2, 1, 1 }    },
    { "JMP SHORT",              0x00, 0xeb, 0x00,       { 4, 3, 3 }    },
    { "CALL",                   0x00, 0xe8, 0x00,       { 6, 3, 3 }    },
    { "RET",                    0x00, 0xc3, 0x00,       { 7, 5, 5 }    },
    { "LOOP",                   0x00, 0xe2, 0x00,       { 7, 6, 6 }    },
    { "CDQ",                    0x00, 0x99, 0x00,       { 2, 3, 3 }    },
    { "NOP",                    0x00, 0x90, 0x00,       { 2, 1, 1 }    },
    { "CLC",                    0x00, 0xf8, 0x00,       { 1, 2, 2 }    },
    { "LODSB",                  0x00, 0xac, 0x00,       { 4, 5, 5 }    },
    { "ES: ADD EAX,EDX",        0x26, 0x01, 0xd0,       { 2, 5, 5 }    },
};

#define COUNT_OF(a) ((int) (sizeof(a) / sizeof((a)[0])))

static int cases    = 0;
static int failures = 0;

static void
check(const char *cpu, const char *name, int clocks, int expected)
{
    cases++;
    if (clocks != expected) {
        printf("FAIL %s: %s = %i clocks, expected %i\n", cpu, name, clocks, expected);
        failures++;
    }
}

static void
add(uint8_t prefix, uint8_t op, uint32_t fetchdat)
{
    codegen_timing_486.start();
    if (prefix)
        codegen_timing_486.prefix(prefix, (fetchdat << 8) | op);
    codegen_timing_486.opcode(op, fetchdat, 0x300, 0);
}

int
main(void)
{
    static const struct {
        const char *name;
        int         cpu_type;
        int         stall;
    } cpus[3] = {
        { "Cx486DX", CPU_Cx486DX, 0 },
        { "Cx486S",  CPU_Cx486S,  1 },
        { "i486DX",  CPU_i486DX,  1 }
    };

    for (int c = 0; c < 3; c++) {
        harness_cpu.cpu_type = cpus[c].cpu_type;
        for (int i = 0; i < COUNT_OF(rows); i++) {
            codegen_block_cycles = 0;
            codegen_timing_486.load(NULL);
            codegen_timing_486.block_start();
            add(rows[i].prefix, rows[i].op, rows[i].fetchdat);
            codegen_timing_486.block_end();
            check(cpus[c].name, rows[i].name, codegen_block_cycles, rows[i].clocks[c]);
        }

        /* ADD EBX,EDX and then MOV EAX,[EBX]: an AGI stall, but not on the Cx486DX */
        codegen_block_cycles = 0;
        codegen_timing_486.block_start();
        add(0, 0x01, 0xd3);
        add(0, 0x8b, 0x03);
        codegen_timing_486.block_end();
        check(cpus[c].name, "ADD EBX,EDX and MOV EAX,[EBX]", codegen_block_cycles, 1 + ((c == 2) ? 1 : 2) + cpus[c].stall);
    }

    printf("integer instructions of the Cx486S and Cx486DX: %i cases, %i failure(s)\n", cases, failures);
    return !!failures;
}
