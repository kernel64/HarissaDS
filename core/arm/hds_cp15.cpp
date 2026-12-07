// HarissaDS - ARM946E-S CP15 system control coprocessor (ARM9 only).
//
// From GBATEK "ARM CP15 System Control Coprocessor" and the ARM946E-S TRM.
// The caches are not simulated: cache maintenance operations are accepted and
// do nothing, except "wait for interrupt" (c7,c0,4 and c7,c8,2), which halts
// the CPU. Their timing is: the protection unit map (cpu->puMap, per 4 KB
// page) says where the I-cache and the D-cache apply, and the bus charges
// the cache timing there (hds_bus.cpp). The map is built as the reference
// (melonDS 1.1, CP15.cpp UpdatePURegion / UpdatePURegions; studied, not
// copied) builds it, including its update order: a region register write
// rebuilds the whole map (regions 0-7 in turn, higher ones winning), but a
// cacheability, write buffer or permission write rewrites only the regions
// whose bits changed, over whatever overlaps them; with the protection unit
// off, the cache enable bits apply to the whole address space. Permission
// checks / aborts are not modelled.
#include "hds_arm_int.h"

#define CP15_MAIN_ID    0x41059461u   // ARMv5TE, ARM946, revision 1
#define CP15_CACHE_TYPE 0x0F0D2112u   // separate 8 KB I / 4 KB D, 32-byte lines
#define CP15_TCM_SIZE   0x00140180u   // ITCM 32 KB, DTCM 16 KB

// Control register: bits 0, 2, 7, 12-19 read/write, bits 3-6 always set,
// everything else zero (GBATEK).
#define CP15_CTRL_RW    0x000FF085u
#define CP15_CTRL_ONE   0x00000078u

// TCM region register -> size in bytes (512 << N). N < 3 (below the 4 KB
// minimum) is treated as an invalid setting: no TCM. N >= 23 (4 GB) covers
// the whole address space.
static u32 tcm_size(u32 reg)
{
    u32 n = (reg >> 1) & 31;
    if (n < 3) return 0;
    if (n >= 23) return 0xFFFFFFFFu;
    return 512u << n;
}

// ---- Protection unit map ----

static void pu_fill(HdsArm *cpu, u32 first, u32 end, u8 v)
{
    u8 *m = cpu->puMap;
    u32 i;
    for (i = first; i < end; i++)
        if (m[i] != v)
        {
            m[i] = v;
            cpu->puGen++;
        }
}

// Region n's pages get its cache bits (protection unit on, region enabled).
static void pu_region(HdsArm *cpu, u32 n)
{
    const HdsCp15 *c = &cpu->cp15;
    u32 rgn = c->region[n], size, start;
    int bits;
    u8 v = 0;
    if (!cpu->puMap || !(c->control & 1) || !(rgn & 1)) return;
    if ((c->control & (1u << 12)) && ((c->cacheConfig[1] >> n) & 1)) v |= HDS_PU_ICACHE;
    if ((c->control & (1u << 2)) && ((c->cacheConfig[0] >> n) & 1)) v |= HDS_PU_DCACHE;
    // 2 << N bytes, at least 4 KB, aligned to its size
    bits = (int)((rgn >> 1) & 0x1F) - 11;
    size = bits > 0 ? (u32)bits : 0;
    start = ((rgn >> 12) >> size) << size;
    pu_fill(cpu, start, start + (1u << size), v);
}

static void pu_regions(HdsArm *cpu, int full)
{
    const HdsCp15 *c = &cpu->cp15;
    u32 n;
    if (!cpu->puMap) return;
    if (!(c->control & 1))
    {
        u8 v = 0;
        if (c->control & (1u << 2)) v |= HDS_PU_DCACHE;
        if (c->control & (1u << 12)) v |= HDS_PU_ICACHE;
        pu_fill(cpu, 0, HDS_PU_PAGES, v);
        return;
    }
    if (full) pu_fill(cpu, 0, HDS_PU_PAGES, 0);
    for (n = 0; n < 8; n++) pu_region(cpu, n);
}

// The regions whose bit (mask 1) or nibble (mask 15) changed.
static void pu_changed(HdsArm *cpu, u32 diff, u32 width)
{
    u32 n;
    for (n = 0; n < 8; n++)
        if ((diff >> (n * width)) & ((1u << width) - 1)) pu_region(cpu, n);
}

void hds_cp15_pu_rebuild(HdsArm *cpu)
{
    pu_regions(cpu, 1);
    cpu->codeCached = cpu->puMap && (cpu->puMap[(cpu->r[15] - ((cpu->cpsr & HDS_PSR_T) ? 4 : 8)) >> 12] & HDS_PU_ICACHE);
}

static void update_derived(HdsArm *cpu)
{
    HdsCp15 *c = &cpu->cp15;
    u32 size = tcm_size(c->dtcmRegion);
    if (size == 0xFFFFFFFFu) c->dtcmBase = 0;
    else c->dtcmBase = (c->dtcmRegion & 0xFFFFF000u) & ~(size - 1);   // base is size-aligned
    c->dtcmSize = (c->control & (1u << 16)) ? size : 0;
    c->itcmSize = (c->control & (1u << 18)) ? tcm_size(c->itcmRegion) : 0;
    c->vectorBase = (c->control & (1u << 13)) ? 0xFFFF0000u : 0;
}

void hds_cp15_reset(HdsArm *cpu)
{
    HdsCp15 *c = &cpu->cp15;
    c->control = 0x00012078u;   // ARM946E-S reset value: DTCM enable, high vectors
    c->cacheConfig[0] = c->cacheConfig[1] = 0;
    c->writeBuffer = 0;
    c->accessPerm[0] = c->accessPerm[1] = 0;
    for (int i = 0; i < 8; i++) c->region[i] = 0;
    c->dtcmRegion = 0;
    c->itcmRegion = 0;
    c->cacheLockdown[0] = c->cacheLockdown[1] = 0;
    c->traceProcess = 0;
    update_derived(cpu);
    pu_regions(cpu, 1);
}

// Standard (2-bit) access permission view of the extended (4-bit) register.
static u32 ap_standard(u32 ext)
{
    u32 r = 0;
    for (int i = 0; i < 8; i++) r |= ((ext >> (4 * i)) & 3) << (2 * i);
    return r;
}

static u32 ap_extended(u32 std)
{
    u32 r = 0;
    for (int i = 0; i < 8; i++) r |= ((std >> (2 * i)) & 3) << (4 * i);
    return r;
}

u32 hds_cp15_read(HdsArm *cpu, u32 cn, u32 cm, u32 op2)
{
    HdsCp15 *c = &cpu->cp15;
    switch (cn)
    {
    case 0:
        if (cm != 0) return 0;
        if (op2 == 1) return CP15_CACHE_TYPE;
        if (op2 == 2) return CP15_TCM_SIZE;
        return CP15_MAIN_ID;   // op2 0 and the reserved 3-7 mirror the main ID
    case 1:
        return (cm == 0 && op2 == 0) ? c->control : 0;
    case 2:
        return (cm == 0 && op2 < 2) ? c->cacheConfig[op2] : 0;
    case 3:
        return (cm == 0 && op2 == 0) ? c->writeBuffer : 0;
    case 5:
        if (cm != 0) return 0;
        if (op2 < 2) return ap_standard(c->accessPerm[op2]);
        if (op2 < 4) return c->accessPerm[op2 - 2];
        return 0;
    case 6:
        return op2 < 2 ? c->region[cm & 7] : 0;   // data / instruction regions are unified
    case 9:
        if (cm == 0 && op2 < 2) return c->cacheLockdown[op2];
        if (cm == 1 && op2 == 0) return c->dtcmRegion;
        if (cm == 1 && op2 == 1) return c->itcmRegion;
        return 0;
    case 13:
        if ((cm == 0 || cm == 1) && op2 == 1) return c->traceProcess;
        return 0;   // FCSE process ID: read-only zero on the DS
    default:
        return 0;   // c7 (write-only), c15 BIST / test registers
    }
}

void hds_cp15_write(HdsArm *cpu, u32 cn, u32 cm, u32 op2, u32 value)
{
    HdsCp15 *c = &cpu->cp15;
    int changed = 0;
    switch (cn)
    {
    case 1:
        if (cm == 0 && op2 == 0)
        {
            u32 old = c->control;
            c->control = (value & CP15_CTRL_RW) | CP15_CTRL_ONE;
            if ((old ^ c->control) & 0x1005) pu_regions(cpu, (old ^ c->control) & 1);
            changed = 1;
        }
        break;
    case 2:
        if (cm == 0 && op2 < 2)
        {
            u32 old = c->cacheConfig[op2];
            c->cacheConfig[op2] = value & 0xFF;
            pu_changed(cpu, old ^ c->cacheConfig[op2], 1);
            changed = 1;
        }
        break;
    case 3:
        if (cm == 0 && op2 == 0)
        {
            u32 old = c->writeBuffer;
            c->writeBuffer = value & 0xFF;
            pu_changed(cpu, old ^ c->writeBuffer, 1);
            changed = 1;
        }
        break;
    case 5:
        if (cm != 0) break;
        if (op2 < 4)
        {
            u32 i = op2 & 1, old = c->accessPerm[i];
            c->accessPerm[i] = op2 < 2 ? ap_extended(value & 0xFFFF) : value;
            pu_changed(cpu, old ^ c->accessPerm[i], 4);
            changed = 1;
        }
        break;
    case 6:
        if (op2 < 2)
        {
            c->region[cm & 7] = value & 0xFFFFF03Fu;
            pu_regions(cpu, 1);
            changed = 1;
        }
        break;
    case 7:
        if ((cm == 0 && op2 == 4) || (cm == 8 && op2 == 2))
            cpu->halted = 1;   // wait for interrupt
        // cache invalidate / clean / prefetch / drain: no caches modelled
        break;
    case 9:
        if (cm == 0 && op2 < 2) c->cacheLockdown[op2] = value & 0x80000003u;   // format B, 4-way
        else if (cm == 1 && op2 == 0) { c->dtcmRegion = value & 0xFFFFF03Eu; changed = 1; }
        else if (cm == 1 && op2 == 1) { c->itcmRegion = value & 0x0000003Eu; changed = 1; }   // ITCM base fixed at 0
        break;
    case 13:
        if ((cm == 0 || cm == 1) && op2 == 1) c->traceProcess = value;
        break;
    default:
        break;
    }
    if (changed)
    {
        update_derived(cpu);
        if (cpu->bus.cp15Changed) cpu->bus.cp15Changed(cpu);
    }
}
