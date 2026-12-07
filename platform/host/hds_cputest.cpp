// HarissaDS - CPU fuzz runner: hdstest --cpu-fuzz DIR [--cpu arm9|arm7]
// [--steps N]
//
// Runs the program built by tools/armfuzz.py (DIR/fuzz.nds) on one CPU with
// a flat bus: 4 MB of main RAM at 0x02000000 (mirrored up to 0x02FFFFFF),
// everything else reads 0 and ignores writes. Starts in a direct-boot-like
// state (SVC mode, IRQ/FIQ off, PC = the binary's entry point), runs until
// the program writes "DONE" to its header (address `header` in
// DIR/meta.json) or the step limit is hit, then writes DIR/ours.ram (4 MB),
// to compare with the oracle's DIR/expected.ram:
//   python tools/armfuzz.py check DIR DIR/ours.ram
// --jit: through the recompiler (PowerPC hosts), in runs of 64 cycles.
// --lockstep: the interpreter and the recompiler side by side on two copies,
// compared (registers, cycles, RAM) every few cycles.
// HDS_JIT_OPTS=MASK (HDS_DS_JIT_*): the recompiler's options for both (else
// HDS_JIT_OPTS_DEFAULT).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/arm/hds_arm.h"
#include "../../core/cart/hds_header.h"
#include "../../core/common/hds_endian.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/jit/hds_jit.h"

void hds_host_jit_init(void);   // hds_jittest.cpp

#define FUZZ_RAM_SIZE 0x400000u
#define FUZZ_MAGIC 0x454E4F44u   // "DONE"

struct FuzzSys
{
    u8 *ram;
    u32 header;
    int done;
    HdsJitDomain *dom;
};

static FuzzSys *fsys(HdsArm *cpu) { return (FuzzSys *)cpu->sys; }

static u8 *fuzz_ptr(HdsArm *cpu, u32 addr)
{
    if ((addr >> 24) != 0x02) return 0;
    return fsys(cpu)->ram + (addr & (FUZZ_RAM_SIZE - 1));
}

// 1 cycle per access (ARM9 data: into dataCycles, as the DS bus does; ARM9
// fetches: through f_code_cost)
static void f_charge(HdsArm *cpu)
{
    if (cpu->arch == 5) cpu->dataCycles += 1;
    else cpu->cycles += 1;
}

static u32 f_fetch32(HdsArm *cpu, u32 addr, int seq)
{
    u8 *p = fuzz_ptr(cpu, addr & ~3u);
    if (cpu->arch != 5) cpu->cycles += 1;
    return p ? hds_load_le32(p) : 0;
}

static u32 f_fetch16(HdsArm *cpu, u32 addr, int seq)
{
    u8 *p = fuzz_ptr(cpu, addr & ~1u);
    if (cpu->arch != 5) cpu->cycles += 1;
    return p ? hds_load_le16(p) : 0;
}

static u32 f_code_cost(HdsArm *cpu, u32 addr, int branch) { (void)cpu; (void)addr; (void)branch; return 1; }

static u32 f_read32(HdsArm *cpu, u32 addr, int seq)
{
    u8 *p = fuzz_ptr(cpu, addr & ~3u);
    f_charge(cpu);
    return p ? hds_load_le32(p) : 0;
}

static u32 f_read16(HdsArm *cpu, u32 addr, int seq)
{
    u8 *p = fuzz_ptr(cpu, addr & ~1u);
    f_charge(cpu);
    return p ? hds_load_le16(p) : 0;
}

static u32 f_read8(HdsArm *cpu, u32 addr, int seq)
{
    u8 *p = fuzz_ptr(cpu, addr);
    f_charge(cpu);
    return p ? *p : 0;
}

static void f_write32(HdsArm *cpu, u32 addr, u32 v, int seq)
{
    u8 *p = fuzz_ptr(cpu, addr & ~3u);
    f_charge(cpu);
    if (p) hds_store_le32(p, v);
    if (p) hds_jit_wrote(fsys(cpu)->dom, p);
    if ((addr & ~3u) == fsys(cpu)->header && v == FUZZ_MAGIC) fsys(cpu)->done = 1;
}

static void f_write16(HdsArm *cpu, u32 addr, u32 v, int seq)
{
    u8 *p = fuzz_ptr(cpu, addr & ~1u);
    f_charge(cpu);
    if (p) hds_store_le16(p, (u16)v);
    if (p) hds_jit_wrote(fsys(cpu)->dom, p);
}

static void f_write8(HdsArm *cpu, u32 addr, u32 v, int seq)
{
    u8 *p = fuzz_ptr(cpu, addr);
    f_charge(cpu);
    if (p) *p = (u8)v;
    if (p) hds_jit_wrote(fsys(cpu)->dom, p);
}

static void f_cp15(HdsArm *cpu) {}

// ---- recompiler hookup: code anywhere in the RAM, every RAM page fast except
// the header one (its "DONE" store must reach f_write32), 1 cycle per access.
static const u8 *f_code_at(void *user, HdsArm *cpu, u32 addr, u32 *avail)
{
    u8 *p = fuzz_ptr(cpu, addr);
    (void)user;
    *avail = p ? 0x4000 - (addr & 0x3FFF) : 0;
    return p;
}

static void f_fill(void *user, HdsArm *cpu, HdsJitPage *rd, HdsJitPage *wr, u32 first, u32 last)
{
    u32 pg;
    (void)user;
    for (pg = first; pg <= last; pg++)
    {
        u8 *p = fuzz_ptr(cpu, pg << 14);
        rd[pg] = p ? (HdsJitPage)(uintptr_t)p : 0;
        wr[pg] = (p && (pg << 14) != (fsys(cpu)->header & ~0x3FFFu)) ? (HdsJitPage)(uintptr_t)p : 0;
    }
}

static int fuzz_jit(HdsArm *cpu, FuzzSys *sys)
{
    HdsJitConfig cfg;
    int i, k;
    hds_host_jit_init();
    sys->dom = hds_jit_domain_create();
    if (!sys->dom) return -1;
    hds_jit_domain_add_memory(sys->dom, sys->ram, FUZZ_RAM_SIZE);
    memset(&cfg, 0, sizeof(cfg));
    cfg.domain = sys->dom;
    cfg.codeBytes = 8u << 20;
    cfg.codeAt = f_code_at;
    cfg.fillPages = f_fill;
    for (i = 0; i < 4; i++)
        for (k = 0; k < 4; k++) cfg.cost[i][k] = 1;
    cfg.scanFirst = 0x02000000u >> 14;
    cfg.scanLast = (0x03000000u >> 14) - 1;
    if (hds_jit_attach(cpu, &cfg))
    {
        hds_jit_domain_destroy(sys->dom);
        sys->dom = 0;
        return -1;
    }
    {
        // HDS_JIT_OPTS=MASK (HDS_DS_JIT_*, as for the machine runs): this CPU's share of it
        const char *opts = getenv("HDS_JIT_OPTS");
        if (opts && *opts) hds_jit_set_options(cpu, hds_ds_jit_cpu_options((u32)strtoul(opts, 0, 0), cpu->arch == 4));
    }
    return 0;
}

static u8 *load_file(const char *path, u32 *size)
{
    FILE *f = fopen(path, "rb");
    long n;
    u8 *p;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return 0; }
    p = (u8 *)malloc((size_t)n + 1);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = 0; }
    fclose(f);
    if (p) p[n] = 0;
    *size = (u32)n;
    return p;
}

// The integer after "key": in a JSON text (enough for meta.json's top level).
static int json_uint(const char *text, const char *key, u32 *out)
{
    char pat[64];
    const char *p;
    sprintf(pat, "\"%s\":", key);
    p = strstr(text, pat);
    if (!p) return -1;
    p += strlen(pat);
    while (*p == ' ') p++;
    *out = (u32)strtoul(p, 0, 10);
    return 0;
}

int hds_cputest_main(int argc, char **argv)
{
    const char *dir = argc >= 3 ? argv[2] : 0;
    int arm7 = 0, i, useJit = 0, lockstep = 0;
    unsigned long maxSteps = 50000000;
    char path[1024];
    u8 *rom, *meta;
    u32 romSize = 0, metaSize = 0;
    HdsCartHeader h;
    const HdsCartBinary *bin;
    FuzzSys sys;
    HdsArm cpu;
    unsigned long steps = 0;
    FILE *f;
    if (!dir)
    {
        printf("usage: hdstest --cpu-fuzz DIR [--cpu arm9|arm7] [--steps N]\n");
        return 2;
    }
    for (i = 3; i < argc; i++)
    {
        if (!strcmp(argv[i], "--cpu") && i + 1 < argc) arm7 = !strcmp(argv[++i], "arm7");
        else if (!strcmp(argv[i], "--steps") && i + 1 < argc) maxSteps = strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--jit")) useJit = 1;
        else if (!strcmp(argv[i], "--lockstep")) lockstep = 1;
    }
    sprintf(path, "%s/fuzz.nds", dir);
    rom = load_file(path, &romSize);
    if (!rom || hds_header_parse(&h, rom, romSize))
    {
        printf("cpu-fuzz: cannot read %s\n", path);
        free(rom);
        return 1;
    }
    sprintf(path, "%s/meta.json", dir);
    meta = load_file(path, &metaSize);
    memset(&sys, 0, sizeof(sys));
    if (!meta || json_uint((const char *)meta, "header", &sys.header))
    {
        printf("cpu-fuzz: no header address in %s\n", path);
        free(rom);
        free(meta);
        return 1;
    }
    if (!arm7)
    {
        // meta.json says which CPU the program was built for
        const char *c = strstr((const char *)meta, "\"cpu\":");
        if (c && strstr(c, "\"arm7\"") && strstr(c, "\"arm7\"") - c < 16) arm7 = 1;
    }
    free(meta);
    bin = arm7 ? &h.arm7 : &h.arm9;
    sys.ram = (u8 *)calloc(1, FUZZ_RAM_SIZE);
    if (!sys.ram || bin->romOffset + bin->size > romSize || (bin->ramAddress >> 24) != 0x02)
    {
        printf("cpu-fuzz: bad %s binary in the header\n", arm7 ? "ARM7" : "ARM9");
        free(rom);
        free(sys.ram);
        return 1;
    }
    for (i = 0; (u32)i < bin->size; i++)
        sys.ram[(bin->ramAddress + (u32)i) & (FUZZ_RAM_SIZE - 1)] = rom[bin->romOffset + (u32)i];
    free(rom);

    memset(&cpu, 0, sizeof(cpu));
    cpu.bus.read32 = f_read32;
    cpu.bus.read16 = f_read16;
    cpu.bus.read8 = f_read8;
    cpu.bus.write32 = f_write32;
    cpu.bus.write16 = f_write16;
    cpu.bus.write8 = f_write8;
    cpu.bus.fetch32 = f_fetch32;
    cpu.bus.fetch16 = f_fetch16;
    cpu.bus.codeCost = f_code_cost;
    cpu.bus.cp15Changed = f_cp15;
    cpu.sys = &sys;
    hds_arm_reset(&cpu, arm7 ? 4 : 5, arm7 ? 1 : 0);
    // direct-boot-like stacks (unused by the fuzz programs, but defined)
    hds_arm_set_banked(&cpu, HDS_BANK_SVC, 13, 0x02FFFC00u);
    hds_arm_set_banked(&cpu, HDS_BANK_IRQ, 13, 0x02FFFB00u);
    hds_arm_set_banked(&cpu, HDS_BANK_USR, 13, 0x02FFFA00u);
    hds_arm_jump(&cpu, bin->entry, 0);
    cpu.cycles = 0;
    if (lockstep)
    {
        // a second CPU on a copy of the RAM, interpreted; this one recompiled
        FuzzSys ref = sys;
        HdsArm rc;
        s64 t = 0;
        unsigned long chunks = 0;
        ref.ram = (u8 *)malloc(FUZZ_RAM_SIZE);
        if (!ref.ram) return 1;
        memcpy(ref.ram, sys.ram, FUZZ_RAM_SIZE);
        ref.dom = 0;
        rc = cpu;
        rc.sys = &ref;
        if (fuzz_jit(&cpu, &sys))
        {
            printf("cpu-fuzz: no recompiler on this host\n");
            return 1;
        }
        while (!sys.done && !ref.done && rc.instructions < maxSteps)
        {
            int k;
            t += 1 + (s64)(chunks % 53);   // varied stopping points
            chunks++;
            hds_arm_run(&rc, t);
            hds_arm_run(&cpu, t);
            for (k = 0; k < 16 && rc.r[k] == cpu.r[k]; k++) {}
            if (k < 16 || rc.cpsr != cpu.cpsr || rc.spsr != cpu.spsr || rc.cycles != cpu.cycles ||
                rc.instructions != cpu.instructions || rc.lastFetchAddr != cpu.lastFetchAddr ||
                rc.interlockCycles != cpu.interlockCycles || rc.branched != cpu.branched ||
                (rc.interlockCycles && rc.interlockReg != cpu.interlockReg) ||
                memcmp(rc.bankR13, cpu.bankR13, sizeof(cpu.bankR13)) || memcmp(rc.bankR14, cpu.bankR14, sizeof(cpu.bankR14)) ||
                memcmp(rc.bankSpsr, cpu.bankSpsr, sizeof(cpu.bankSpsr)) || memcmp(rc.bankFiq, cpu.bankFiq, sizeof(cpu.bankFiq)) ||
                memcmp(rc.bankUsr8, cpu.bankUsr8, sizeof(cpu.bankUsr8)) ||
                (chunks % 64 == 0 && memcmp(ref.ram, sys.ram, FUZZ_RAM_SIZE)))
            {
                u32 pcs[8], n = hds_jit_recent_blocks(&cpu, pcs, 8), b;
                printf("cpu-fuzz LOCKSTEP DIFF after %lu runs (target %lld)\n", chunks, (long long)t);
                printf("  interp: pc %08X cpsr %08X cycles %lld insns %llu last %08X il %d/%d br %d\n", rc.r[15], rc.cpsr,
                       (long long)rc.cycles, (unsigned long long)rc.instructions, rc.lastFetchAddr, rc.interlockReg,
                       rc.interlockCycles, rc.branched);
                printf("  jit:    pc %08X cpsr %08X cycles %lld insns %llu last %08X il %d/%d br %d\n", cpu.r[15],
                       cpu.cpsr, (long long)cpu.cycles, (unsigned long long)cpu.instructions, cpu.lastFetchAddr,
                       cpu.interlockReg, cpu.interlockCycles, cpu.branched);
                for (k = 0; k < 16; k++)
                    if (rc.r[k] != cpu.r[k]) printf("  r%d: interp %08X jit %08X\n", k, rc.r[k], cpu.r[k]);
                printf("  last blocks:");
                for (b = 0; b < n; b++) printf(" %08X%s", pcs[b] & ~1u, (pcs[b] & 1) ? "t" : "");
                printf("\n");
                return 1;
            }
        }
        printf("cpu-fuzz LOCKSTEP OK: %lu runs, %llu instructions, RAM %s\n", chunks, (unsigned long long)cpu.instructions,
               memcmp(ref.ram, sys.ram, FUZZ_RAM_SIZE) ? "DIFFERS" : "same");
        steps = (unsigned long)cpu.instructions;
        free(ref.ram);
    }
    else if (useJit)
    {
        if (fuzz_jit(&cpu, &sys))
        {
            printf("cpu-fuzz: no recompiler on this host\n");
            return 1;
        }
        while (!sys.done && cpu.instructions < maxSteps) hds_arm_run(&cpu, cpu.cycles + 64);
        steps = (unsigned long)cpu.instructions;
    }
    else
        while (!sys.done && steps < maxSteps)
        {
            hds_arm_step(&cpu);
            steps++;
        }
    for (i = 0; sys.done && i < 8; i++)   // let it store the case count after the magic
        hds_arm_step(&cpu);
    {
        u32 progress = hds_load_le32(sys.ram + ((sys.header + 8) & (FUZZ_RAM_SIZE - 1)));
        u32 count = hds_load_le32(sys.ram + ((sys.header + 4) & (FUZZ_RAM_SIZE - 1)));
        printf("cpu-fuzz: %s, %s after %lu steps (%lld cycles), %u cases done, pc %08X cpsr %08X\n",
               arm7 ? "arm7" : "arm9", sys.done ? "DONE" : "step limit", steps, (long long)cpu.cycles,
               sys.done ? count : progress, cpu.r[15], cpu.cpsr);
    }
    sprintf(path, "%s/ours.ram", dir);
    f = fopen(path, "wb");
    if (!f || fwrite(sys.ram, 1, FUZZ_RAM_SIZE, f) != FUZZ_RAM_SIZE)
    {
        printf("cpu-fuzz: cannot write %s\n", path);
        if (f) fclose(f);
        free(sys.ram);
        return 1;
    }
    fclose(f);
    if (sys.dom)
    {
        HdsJitStats st;
        hds_jit_get_stats(&cpu, &st);
        printf("cpu-fuzz: jit %llu blocks, %llu guest insns, %.1f hot words per insn, %llu fallbacks, %llu interpreted\n",
               (unsigned long long)st.blocks, (unsigned long long)st.guestInsns,
               st.guestInsns ? (double)st.hostWords / (double)st.guestInsns : 0.0, (unsigned long long)st.fallbacks,
               (unsigned long long)st.interpreted);
        hds_jit_detach(&cpu);
        hds_jit_domain_destroy(sys.dom);
    }
    free(sys.ram);
    return sys.done ? 0 : 1;
}
