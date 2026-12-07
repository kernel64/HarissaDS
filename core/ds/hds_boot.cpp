// HarissaDS - direct boot: puts the machine in the state the BIOS and the
// firmware leave it in when they start a cartridge, without running them.
// Sources: GBATEK "BIOS RAM Usage" (RAM contents and registers at cartridge
// boot time), "DS Cartridge Header"; the I/O and CP15 values the reference
// oracle's direct boot sets (mdsoracle --dump-state -1) where GBATEK says
// nothing. BIOS boot (running the real BIOS and firmware) is the exact path.
#include "hds_ds.h"
#include "hds_spu.h"

#include <string.h>

#include "../common/hds_endian.h"

static void ram32(HdsDs *ds, u32 addr, u32 v) { hds_store_le32(ds->mainRam + (addr & (HDS_MAIN_RAM_SIZE - 1)), v); }
static void ram16(HdsDs *ds, u32 addr, u16 v) { hds_store_le16(ds->mainRam + (addr & (HDS_MAIN_RAM_SIZE - 1)), v); }

// Copies a binary to its load address through the ARM9 or ARM7 view of memory
// (an ARM7 binary may go to the shared or ARM7 WRAM).
static void load_binary(HdsDs *ds, const HdsCartBinary *b, int arm7)
{
    u32 i;
    for (i = 0; i < b->size; i++)
    {
        u32 src = b->romOffset + i, dst = b->ramAddress + i;
        u8 v = (ds->cart.rom && src < ds->cart.romSize) ? hds_cart_rom_byte(&ds->cart, src) : 0;
        if ((dst >> 24) == 0x02) ds->mainRam[dst & (HDS_MAIN_RAM_SIZE - 1)] = v;
        else if (arm7 && dst >= 0x03800000 && dst < 0x04000000) ds->wram7[dst & 0xFFFF] = v;
        else if (arm7 && (dst >> 24) == 0x03) ds->swram[dst & 0x7FFF] = v;   // WRAMCNT = 3: all shared WRAM to the ARM7
    }
}

static void setup_cpu(HdsArm *cpu, u32 entry, u32 spSys, u32 spIrq, u32 spSvc)
{
    int i;
    for (i = 0; i < 16; i++) cpu->r[i] = 0;
    hds_arm_set_cpsr(cpu, HDS_MODE_SYS | HDS_PSR_I | HDS_PSR_F);
    hds_arm_set_banked(cpu, HDS_BANK_IRQ, 13, spIrq);
    hds_arm_set_banked(cpu, HDS_BANK_IRQ, 14, 0);
    hds_arm_set_banked(cpu, HDS_BANK_SVC, 13, spSvc);
    hds_arm_set_banked(cpu, HDS_BANK_SVC, 14, 0);
    cpu->r[13] = spSys;
    cpu->r[12] = entry;
    cpu->r[14] = entry;
    hds_arm_jump(cpu, entry, 0);
}

void hds_boot_direct(HdsDs *ds)
{
    HdsCart *c = &ds->cart;
    const HdsCartHeader *h = &c->header;
    u32 i, us;

    // Built-in BIOS: the Nintendo logo into the ARM9 BIOS (FFFF0020h), from the
    // cartridge header as the real BIOS has it (games may compare it with a GBA
    // cartridge's)
    if (ds->hleBios)
        for (i = 0; i < 0x9C; i++) ds->bios9[0x20 + i] = (c->rom && 0xC0 + i < c->romSize) ? c->rom[0xC0 + i] : 0;

    // Cartridge header copy, binaries
    for (i = 0; i < 0x170; i++)
        ds->mainRam[(0x027FFE00u + i) & (HDS_MAIN_RAM_SIZE - 1)] = (c->rom && i < c->romSize) ? c->rom[i] : 0;
    load_binary(ds, &h->arm9, 0);
    load_binary(ds, &h->arm7, 1);
    // Secure area (ARM9 code from ROM 4000h-7FFFh, GBATEK "DS Cartridge Secure
    // Area"): its first 2 KB as the BIOS leaves them (decrypted if the dump is
    // encrypted, "encryObj" -> E7FFDEFFh x 2, or all E7FFDEFFh when the ID is
    // missing, as homebrew has it)
    if (h->arm9.romOffset == 0x4000)
    {
        u8 area[0x800];
        hds_cart_boot_secure_area(ds, area);
        for (i = 0; i < 0x800; i += 4) ram32(ds, h->arm9.ramAddress + i, hds_load_le32(area + i));
    }

    // BIOS / firmware RAM variables (GBATEK "BIOS RAM Usage")
    ram32(ds, 0x027FF800, c->chipId);
    ram32(ds, 0x027FF804, c->chipId);
    ram16(ds, 0x027FF808, h->headerCrc);
    ram16(ds, 0x027FF80A, h->secureAreaCrc);
    // 27FF810h (GBATEK: "usually FFFFh") and 27FF880h/884h (GBATEK: 7 and 6)
    // are left 0, and 27FF874h/876h hold the firmware CRCs, as in the
    // reference's direct boot: keeps main RAM hashes comparable frame by
    // frame. BIOS boot sets them for real. (docs/REFERENCE.md decisions log)
    ram16(ds, 0x027FF850, 0x5835);
    ram16(ds, 0x027FF874, hds_load_le16(ds->firmware + 0x26));
    ram16(ds, 0x027FF876, hds_load_le16(ds->firmware + 0x04));
    ram16(ds, 0x027FFC30, 0xFFFF);   // GBA cartridge header [BEh]: no GBA cartridge
    ram32(ds, 0x027FFC00, c->chipId);
    ram32(ds, 0x027FFC04, c->chipId);
    ram16(ds, 0x027FFC08, h->headerCrc);
    ram16(ds, 0x027FFC0A, h->secureAreaCrc);
    ram16(ds, 0x027FFC10, 0x5835);
    ram16(ds, 0x027FFC40, 1);   // boot indicator: normal
    // firmware user settings (the newer valid copy)
    us = (u32)hds_load_le16(ds->firmware + 0x20) * 8;
    if (us + 0x200 <= HDS_FIRMWARE_SIZE)
    {
        const u8 *a = ds->firmware + us, *b = a + 0x100;
        const u8 *src = ((hds_load_le16(b + 0x70) - hds_load_le16(a + 0x70)) & 0x7F) == 1 ? b : a;
        for (i = 0; i < 0x70; i++) ds->mainRam[(0x027FFC80u + i) & (HDS_MAIN_RAM_SIZE - 1)] = src[i];
        ram32(ds, 0x027FF868, us);
    }

    // Memory and power control
    ds->wramcnt = 3;
    ds->powcnt1 = 0x820F;
    ds->powcnt2 = 0x0001;
    ds->wifiwaitcnt = 0x0030;   // as the firmware leaves it (melonDS 1.1 direct boot)
    ds->biosprot = 0x1204;
    ds->rcnt = 0x8000;
    ds->io9.postflg = 1;
    ds->io7.postflg = 1;
    hds_spu_io_write(ds, 0x04000504, 0x0200, 2);   // SOUNDBIAS, as the BIOS leaves it (in the sound unit)
    c->auxSpiCnt = 0x8000;

    // CP15 as left at cartridge start (values of the reference's direct boot)
    hds_cp15_write(&ds->arm9, 2, 0, 0, 0x00000042);   // data / code cacheable: regions 1, 6
    hds_cp15_write(&ds->arm9, 2, 0, 1, 0x00000042);
    hds_cp15_write(&ds->arm9, 3, 0, 0, 0x00000002);   // write buffer: region 1
    hds_cp15_write(&ds->arm9, 5, 0, 2, 0x15111011);   // extended data / code permissions
    hds_cp15_write(&ds->arm9, 5, 0, 3, 0x05100011);
    hds_cp15_write(&ds->arm9, 6, 0, 0, 0x04000033);
    hds_cp15_write(&ds->arm9, 6, 1, 0, 0x0200002B);
    hds_cp15_write(&ds->arm9, 6, 2, 0, 0x00000000);
    hds_cp15_write(&ds->arm9, 6, 3, 0, 0x08000035);
    hds_cp15_write(&ds->arm9, 6, 4, 0, 0x0300001B);
    hds_cp15_write(&ds->arm9, 6, 5, 0, 0x00000000);
    hds_cp15_write(&ds->arm9, 6, 6, 0, 0xFFFF001D);
    hds_cp15_write(&ds->arm9, 6, 7, 0, 0x027FF017);
    hds_cp15_write(&ds->arm9, 9, 1, 0, 0x0300000A);   // DTCM at 3000000h, 16 KB
    hds_cp15_write(&ds->arm9, 9, 1, 1, 0x00000020);   // ITCM 32 MB
    hds_cp15_write(&ds->arm9, 1, 0, 0, 0x00012078);

    // CPUs (GBATEK: register settings at cartridge boot time)
    setup_cpu(&ds->arm9, h->arm9.entry, 0x03002F7C, 0x03003F80, 0x03003FC0);
    setup_cpu(&ds->arm7, h->arm7.entry, 0x0380FD80, 0x0380FF80, 0x0380FFC0);
}
