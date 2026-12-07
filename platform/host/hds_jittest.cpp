// HarissaDS - recompiler support for the headless runner:
//   code memory on ppc64 Linux (mmap RWX; QEMU or a real PowerPC host),
//   hdstest --lockstep: two machines, one interpreted, one recompiled, run
//   slice by slice and compared after every slice (every CPU register, bank,
//   cycle and instruction count) and their memories every N slices and at
//   every frame end; stops at the first difference and prints both states and
//   the blocks the recompiled CPU ran last.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_log.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/ds/hds_jit_lockstep.h"
#include "../../core/jit/hds_jit.h"

#if HDS_JIT_ENABLED && defined(__linux__)
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#endif

void hds_ds_set_rtc(HdsDs *ds, const u32 *ymdhms);
int hds_ds_set_save(HdsDs *ds, u32 size, const u8 *data, u32 dataSize);

#define HOST_CODE_BYTES (64u << 20)
// HDS_JIT_NEAR=1: 32 MB of code memory right below the executable (non-PIE
// ppc64, text at 0x10000000), so that helpers are within a bl's reach
// (HDS_JIT_OPT_DIRECTCALL: the ARM7's code, and the ARM9's once it has
// grown past the first megabytes; the console's code section is near too)
#define HOST_NEAR_BASE 0x0E000000ul
#define HOST_NEAR_BYTES (32u << 20)

#if HDS_JIT_ENABLED && defined(__linux__)
static void *s_hostCode;
static u32 s_hostCodeBytes = HOST_CODE_BYTES;

static void host_flush(void *p, u32 bytes)
{
    __builtin___clear_cache((char *)p, (char *)p + bytes);
}

// A crash in generated code: where, and the words around it (for objdump).
static void host_segv(int sig, siginfo_t *si, void *uc)
{
    const ucontext_t *u = (const ucontext_t *)uc;
    const unsigned long *g = (const unsigned long *)u->uc_mcontext.gp_regs;
    unsigned long nip = g[32], k;
    fprintf(stderr, "[jit] signal %d at nip %016lx (code memory +%lx), fault address %p, lr %016lx\n", sig, nip,
            nip - (unsigned long)s_hostCode, si->si_addr, g[36]);
    for (k = 0; k < 32; k++)
        fprintf(stderr, "  r%-2lu %016lx%s", k, g[k], (k & 3) == 3 ? "\n" : "");
    if (nip >= (unsigned long)s_hostCode && nip < (unsigned long)s_hostCode + s_hostCodeBytes)
    {
        const u32 *w = (const u32 *)(nip - 64);
        fprintf(stderr, "  code from nip-64:");
        for (k = 0; k < 32; k++) fprintf(stderr, " %08x", w[k]);
        fprintf(stderr, "\n");
    }
    _exit(139);
}

// HDS_JIT_DUMP=FILE: every compiled block appended (header line, then the
// words as hex: disassemble with powerpc64-linux-gnu-objdump).
static FILE *s_dump;

static void dump_block(const HdsArm *cpu, u32 pc, int thumb, u32 n, const u32 *code, u32 hot, const u32 *coldCode, u32 cold)
{
    u32 i;
    fprintf(s_dump, "# arm%d %08X%s %u insns, %u hot + %u cold words\n", cpu->id ? 7 : 9, pc, thumb ? "t" : "", n, hot, cold);
    for (i = 0; i < hot + cold; i++) fprintf(s_dump, "%08x%s", i < hot ? code[i] : coldCode[i - hot], (i & 7) == 7 ? "\n" : " ");
    fprintf(s_dump, "\n");
}

// HDS_JIT_FALLBACKS=FILE: every interpreter fallback's opcode (sort | uniq -c).
static FILE *s_fb;

static void log_fallback(const HdsArm *cpu, u32 op, int thumb)
{
    fprintf(s_fb, thumb ? "arm%d t %04X\n" : "arm%d a %08X\n", cpu->id ? 7 : 9, op);
}
#endif

void hds_host_jit_init(void)
{
#if HDS_JIT_ENABLED && defined(__linux__)
    static void *mem;
    struct sigaction sa;
    if (mem) return;
    if (getenv("HDS_JIT_DUMP") && (s_dump = fopen(getenv("HDS_JIT_DUMP"), "w")) != 0) hds_jit_block_hook = dump_block;
    if (getenv("HDS_JIT_FALLBACKS") && (s_fb = fopen(getenv("HDS_JIT_FALLBACKS"), "w")) != 0) hds_jit_fallback_hook = log_fallback;
    // HDS_JIT_IPCHECK=1: the ARM9's stale state poisoned around general slice ends in place (HDS_DS_JIT_INPLACEGEN)
    if (getenv("HDS_JIT_IPCHECK")) hds_jit_inplace_check = atoi(getenv("HDS_JIT_IPCHECK"));
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = host_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGILL, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    if (getenv("HDS_JIT_NEAR") && atoi(getenv("HDS_JIT_NEAR")))
    {
        mem = mmap((void *)HOST_NEAR_BASE, HOST_NEAR_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem != MAP_FAILED && mem != (void *)HOST_NEAR_BASE)
        {
            munmap(mem, HOST_NEAR_BYTES);
            mem = MAP_FAILED;
        }
        if (mem == MAP_FAILED)
        {
            fprintf(stderr, "[jit] HDS_JIT_NEAR: cannot map code memory at %lx\n", HOST_NEAR_BASE);
            mem = 0;
            return;
        }
        s_hostCodeBytes = HOST_NEAR_BYTES;
    }
    else
        mem = mmap(0, HOST_CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED)
    {
        mem = 0;
        return;
    }
    s_hostCode = mem;
    hds_jit_set_code_memory(mem, s_hostCodeBytes, host_flush);
#endif
}

// Code memory per CPU for the host runs.
#define JIT_BYTES9 (24u << 20)
#define JIT_BYTES7 (8u << 20)

// HDS_JIT_OPTS=MASK: hds_ds_jit_set_options (HDS_DS_JIT_*, the console's
// jitopts=), for every machine run with the recompiler (runs, lockstep).
int hds_host_jit_enable(HdsDs *ds)
{
    const char *opts = getenv("HDS_JIT_OPTS");
    if (opts && *opts) hds_ds_jit_set_options(ds, (u32)strtoul(opts, 0, 0));
    if (hds_ds_jit_enable(ds, JIT_BYTES9, JIT_BYTES7))
    {
        HDS_ERROR("--jit: no recompiler on this host (64-bit PowerPC only)");
        return -1;
    }
    return 0;
}

static void print_stats1(const char *name, HdsArm *cpu)
{
    HdsJitStats s;
    hds_jit_get_stats(cpu, &s);
    fprintf(stderr,
            "[jit] %s: %llu entries, %llu interpreted, %llu blocks (%llu guest insns, %.1f hot + %.1f cold PPC words "
            "per insn), %llu fallbacks, %llu send turns, %llu links, %llu invalidations, %llu flushes, code %u / %u KB, host %llu KB\n",
            name, (unsigned long long)s.entries, (unsigned long long)s.interpreted, (unsigned long long)s.blocks,
            (unsigned long long)s.guestInsns, s.guestInsns ? (double)s.hostWords / (double)s.guestInsns : 0.0,
            s.guestInsns ? (double)s.coldWords / (double)s.guestInsns : 0.0, (unsigned long long)s.fallbacks,
            (unsigned long long)s.sendTurns, (unsigned long long)s.links, (unsigned long long)s.invalidations, (unsigned long long)s.flushes,
            s.codeUsed >> 10, s.codeSize >> 10, (unsigned long long)(s.hostBytes >> 10));
    fprintf(stderr,
            "[jit] %s exits: %llu runs (%llu chained), %llu turns, %llu irqs; target %llu, stop %llu, unlinked %llu, "
            "jump %llu, bx %llu, ldpc %llu, alupc %llu; body links %llu, body entries %llu; in place %llu\n",
            name, (unsigned long long)s.runs, (unsigned long long)s.chained, (unsigned long long)s.turns, (unsigned long long)s.irqs,
            (unsigned long long)s.exitTarget, (unsigned long long)s.exitStop, (unsigned long long)s.exitUnlinked,
            (unsigned long long)s.exitJump[0], (unsigned long long)s.exitJump[1], (unsigned long long)s.exitJump[2],
            (unsigned long long)s.exitJump[3], (unsigned long long)s.bodyLinks, (unsigned long long)s.bodyEntries,
            (unsigned long long)s.inPlace);
    fprintf(stderr,
            "[jit] %s slice ends: %llu stored first (hds_jit_slice_end), in place %llu fast + %llu general; general declined: "
            "hook %llu, code %llu, irq %llu, breach %llu\n",
            name, (unsigned long long)s.sliceFull, (unsigned long long)s.inPlace, (unsigned long long)s.inPlaceGen,
            (unsigned long long)s.ipDeclined[HDS_JIT_IPD_HOOK], (unsigned long long)s.ipDeclined[HDS_JIT_IPD_CODE],
            (unsigned long long)s.ipDeclined[HDS_JIT_IPD_IRQ], (unsigned long long)s.ipDeclined[HDS_JIT_IPD_BREACH]);
    fprintf(stderr, "[jit] %s math writes without the bus: %llu\n", name, (unsigned long long)s.mathWrites);
}

void hds_host_jit_stats(HdsDs *ds)
{
    print_stats1("arm9", &ds->arm9);
    print_stats1("arm7", &ds->arm7);
}

// ---------------------------------------------------------------------------
// Lockstep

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
    p = (u8 *)malloc((size_t)n);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = 0; }
    fclose(f);
    *size = (u32)n;
    return p;
}

static HdsDs *make_machine(const u8 *rom, u32 romSize, const u8 *b9, const u8 *b7, const u8 *fw, u32 nfw, u32 saveSize,
                           int bootBios, int hleBios)
{
    static const u32 rtc[6] = { 2000, 1, 1, 0, 0, 0 };
    HdsDs *ds = hds_ds_create();
    if (!ds) return 0;
    if (b9 && b7 && !hleBios) hds_ds_set_bios(ds, b9, b7, fw, nfw);
    if (hleBios)
    {
        hds_ds_set_bios(ds, 0, 0, fw, nfw);
        hds_ds_set_bios_hle(ds);
    }
    if (hds_ds_load_rom(ds, rom, romSize))
    {
        hds_ds_destroy(ds);
        return 0;
    }
    hds_ds_set_rtc(ds, rtc);
    if (saveSize) hds_ds_set_save(ds, saveSize, 0, 0);
    hds_ds_reset(ds, !bootBios);
    return ds;
}

static void dump_cpu(const char *tag, const HdsArm *c)
{
    int i;
    fprintf(stderr, "  %s:", tag);
    for (i = 0; i < 16; i++) fprintf(stderr, " r%d=%08X", i, c->r[i]);
    fprintf(stderr, "\n     cpsr=%08X spsr=%08X cycles=%lld insns=%llu halted=%d irq=%d last=%08X br=%d il=%d/%d\n", c->cpsr,
            c->spsr, (long long)c->cycles, (unsigned long long)c->instructions, c->halted, c->irqLine, c->lastFetchAddr,
            c->branched, c->interlockReg, c->interlockCycles);
}

// First differing field of two CPU states (NULL: identical).
static const char *cpu_diff(const HdsArm *a, const HdsArm *b)
{
    int i;
    for (i = 0; i < 16; i++)
        if (a->r[i] != b->r[i]) return "r";
    if (a->cpsr != b->cpsr) return "cpsr";
    if (a->spsr != b->spsr) return "spsr";
    if (memcmp(a->bankFiq, b->bankFiq, sizeof(a->bankFiq)) || memcmp(a->bankUsr8, b->bankUsr8, sizeof(a->bankUsr8)) ||
        memcmp(a->bankR13, b->bankR13, sizeof(a->bankR13)) || memcmp(a->bankR14, b->bankR14, sizeof(a->bankR14)) ||
        memcmp(a->bankSpsr, b->bankSpsr, sizeof(a->bankSpsr)))
        return "banks";
    if (a->cycles != b->cycles) return "cycles";
    if (a->instructions != b->instructions) return "instructions";
    if (a->halted != b->halted) return "halted";
    if (a->irqLine != b->irqLine) return "irqLine";
    if (a->lastFetchAddr != b->lastFetchAddr) return "lastFetchAddr";
    if (a->branched != b->branched) return "branched";
    if (a->codeCached != b->codeCached) return "codeCached";
    if (a->interlockCycles != b->interlockCycles || (a->interlockCycles && a->interlockReg != b->interlockReg))
        return "interlock";
    if (memcmp(&a->cp15, &b->cp15, sizeof(a->cp15))) return "cp15";
    return 0;
}

static const char *mem_diff(const HdsDs *a, const HdsDs *b, u32 *where)
{
    struct M { const char *name; const u8 *pa, *pb; u32 size; } m[] = {
        { "mainram", a->mainRam, b->mainRam, HDS_MAIN_RAM_SIZE }, { "swram", a->swram, b->swram, HDS_SWRAM_SIZE },
        { "wram7", a->wram7, b->wram7, HDS_WRAM7_SIZE },          { "itcm", a->itcm, b->itcm, HDS_ITCM_SIZE },
        { "dtcm", a->dtcm, b->dtcm, HDS_DTCM_SIZE },              { "palette", a->palette, b->palette, HDS_PALETTE_SIZE },
        { "oam", a->oam, b->oam, HDS_OAM_SIZE },                  { "vram", a->vram, b->vram, HDS_VRAM_SIZE },
        { "wifi", (const u8 *)&a->wifi, (const u8 *)&b->wifi, (u32)sizeof(HdsWifi) },
    };
    u32 i, k;
    for (i = 0; i < sizeof(m) / sizeof(m[0]); i++)
        if (memcmp(m[i].pa, m[i].pb, m[i].size))
        {
            for (k = 0; k < m[i].size && m[i].pa[k] == m[i].pb[k]; k++) {}
            *where = k;
            return m[i].name;
        }
    if (memcmp(&a->io9, &b->io9, sizeof(a->io9))) return "io9";
    if (memcmp(&a->io7, &b->io7, sizeof(a->io7))) return "io7";
    if (memcmp(a->evTime, b->evTime, sizeof(a->evTime)) || a->now != b->now) return "scheduler";
    return 0;
}

static void dump_blocks(HdsArm *cpu)
{
    u32 pcs[16], n = hds_jit_recent_blocks(cpu, pcs, 16), i, k;
    fprintf(stderr, "  last blocks entered (newest first):");
    for (i = 0; i < n; i++) fprintf(stderr, " %08X%s", pcs[i] & ~1u, (pcs[i] & 1) ? "t" : "");
    fprintf(stderr, "\n");
    for (i = 0; i < n && i < 3; i++)
    {
        HdsArm t = *cpu;
        int thumb = pcs[i] & 1;
        u32 pc = pcs[i] & ~1u;
        fprintf(stderr, "  block %08X:", pc);
        for (k = 0; k < 16; k++)
        {
            u32 op = thumb ? t.bus.fetch16(&t, pc + 2 * k, 0) : t.bus.fetch32(&t, pc + 4 * k, 0);
            fprintf(stderr, thumb ? " %04X" : " %08X", op);
        }
        fprintf(stderr, "\n");
    }
}

int hds_lockstep_main(int argc, char **argv)
{
    const char *romPath = 0, *biosDir = 0;
    long frames = 100, f;
    int bootBios = 0, i, coarse = 0, noLinks = 0, jitEarly = 0, hleBios = 0;
    u32 ramEvery = 64, maxInsns = 0, saveSize = 0;
    u32 romSize = 0, n9 = 0, n7 = 0, nfw = 0;
    u8 *rom, *b9 = 0, *b7 = 0, *fw = 0;
    HdsDs *ref, *jit;
    unsigned long long slices = 0;
    for (i = 2; i < argc; i++)
    {
        const char *a = argv[i];
        int more = i + 1 < argc;
        if (i == 2 && a[0] != '-') romPath = a;
        else if (!strcmp(a, "--rom") && more) romPath = argv[++i];
        else if (!strcmp(a, "--frames") && more) frames = strtol(argv[++i], 0, 10);
        else if (!strcmp(a, "--bios-dir") && more) biosDir = argv[++i];
        else if (!strcmp(a, "--bios-boot")) bootBios = 1;
        else if (!strcmp(a, "--hle-bios")) hleBios = 1;
        else if (!strcmp(a, "--ram-every") && more) ramEvery = (u32)strtoul(argv[++i], 0, 0);
        else if (!strcmp(a, "--max-insns") && more) maxInsns = (u32)strtoul(argv[++i], 0, 0);
        else if (!strcmp(a, "--save-size") && more) saveSize = (u32)strtoul(argv[++i], 0, 0);
        else if (!strcmp(a, "--coarse")) coarse = 1;      // the host-only slice compare (no checkpoints)
        else if (!strcmp(a, "--no-links")) noLinks = 1;
        else if (!strcmp(a, "--jit-early")) jitEarly = 1;   // reset again with the JIT attached (the Xbox player's old order)
        else if (!strcmp(a, "--jit") || !strcmp(a, "--jit-stats")) {}
        else
        {
            HDS_ERROR("--lockstep: unknown option '%s'", a);
            return 3;
        }
    }
    if (!romPath)
    {
        printf("hdstest --lockstep ROM [--frames N] [--bios-dir DIR] [--bios-boot] [--hle-bios] [--ram-every SLICES]\n"
               "        [--max-insns N] [--save-size BYTES] [--no-links] [--coarse] [--jit-early]\n");
        return 3;
    }
    rom = load_file(romPath, &romSize);
    if (!rom)
    {
        HDS_ERROR("cannot read %s", romPath);
        return 1;
    }
    if (biosDir)
    {
        char p[1024];
        sprintf(p, "%.1000s/bios9.bin", biosDir);
        b9 = load_file(p, &n9);
        sprintf(p, "%.1000s/bios7.bin", biosDir);
        b7 = load_file(p, &n7);
        sprintf(p, "%.1000s/firmware.bin", biosDir);
        fw = load_file(p, &nfw);
    }
    ref = make_machine(rom, romSize, b9, b7, fw, nfw, saveSize, bootBios, hleBios);
    jit = make_machine(rom, romSize, b9, b7, fw, nfw, saveSize, bootBios, hleBios);
    free(rom);
    free(b9);
    free(b7);
    free(fw);
    if (!ref || !jit)
    {
        HDS_ERROR("cannot set up the machines");
        return 1;
    }
    hds_host_jit_init();
    if (hds_host_jit_enable(jit)) return 1;
    if (jitEarly) hds_ds_reset(jit, !bootBios);
    if (!coarse)
    {
        // the portable checkpoint lockstep (core/ds/hds_jit_lockstep.h), as on the console
        HdsJitLockstepOptions o;
        int r;
        memset(&o, 0, sizeof(o));
        o.frames = (u32)frames;
        o.memEvery = ramEvery;
        o.noLinks = noLinks;
        o.maxInsns = maxInsns;
        r = hds_jit_lockstep_run(ref, jit, &o);
        if (r == 0) printf("LOCKSTEP OK: %ld frames\n", frames);
        else printf("LOCKSTEP DIFF (result %d)\n", r);
        hds_host_jit_stats(jit);
        hds_ds_destroy(jit);
        hds_ds_destroy(ref);
        return r == 0 ? 0 : 1;
    }
    if (maxInsns)
    {
        hds_jit_set_max_insns(&jit->arm9, maxInsns);
        hds_jit_set_max_insns(&jit->arm7, maxInsns);
    }
    for (f = 0; f < frames; f++)
    {
        int done = 0;
        while (!done)
        {
            const char *d9, *d7, *dm = 0;
            u32 where = 0;
            int dr = hds_ds_run_slice(ref), dj = hds_ds_run_slice(jit);
            slices++;
            done = dr;
            d9 = cpu_diff(&ref->arm9, &jit->arm9);
            d7 = cpu_diff(&ref->arm7, &jit->arm7);
            if (!d9 && !d7 && (dr != dj || (ramEvery && slices % ramEvery == 0) || dr)) dm = mem_diff(ref, jit, &where);
            if (dr != dj && !dm) dm = "frame end";
            if (d9 || d7 || dm)
            {
                fprintf(stderr, "LOCKSTEP DIFF frame %ld slice %llu (now %lld): %s%s%s%s%s", f, slices, (long long)ref->now,
                        d9 ? "arm9 " : "", d9 ? d9 : "", d7 ? " arm7 " : "", d7 ? d7 : "", dm ? " memory " : "");
                if (dm) fprintf(stderr, "%s @ %X", dm, where);
                fprintf(stderr, "\n");
                dump_cpu("arm9 interp", &ref->arm9);
                dump_cpu("arm9 jit   ", &jit->arm9);
                dump_cpu("arm7 interp", &ref->arm7);
                dump_cpu("arm7 jit   ", &jit->arm7);
                fprintf(stderr, " arm9:\n");
                dump_blocks(&jit->arm9);
                fprintf(stderr, " arm7:\n");
                dump_blocks(&jit->arm7);
                hds_host_jit_stats(jit);
                return 1;
            }
        }
    }
    printf("LOCKSTEP OK: %ld frames, %llu slices, ARM9 %llu instructions, ARM7 %llu\n", frames, slices,
           (unsigned long long)jit->arm9.instructions, (unsigned long long)jit->arm7.instructions);
    hds_host_jit_stats(jit);
    hds_ds_destroy(jit);
    hds_ds_destroy(ref);
    return 0;
}
