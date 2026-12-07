#include "hds_header.h"

#include <string.h>

#include "../common/hds_crc32.h"
#include "../common/hds_endian.h"

static void copy_text(char *dst, const u8 *src, int n)
{
    int i;
    for (i = 0; i < n; i++)
    {
        u8 c = src[i];
        dst[i] = (c >= 0x20 && c < 0x7F) ? (char)c : (c ? '?' : 0);
    }
    dst[n] = 0;
}

static void read_binary(HdsCartBinary *b, const u8 *p)
{
    b->romOffset = hds_load_le32(p);
    b->entry = hds_load_le32(p + 4);
    b->ramAddress = hds_load_le32(p + 8);
    b->size = hds_load_le32(p + 12);
}

int hds_header_parse(HdsCartHeader *h, const u8 *rom, u32 size)
{
    memset(h, 0, sizeof(*h));
    if (!rom || size < HDS_HEADER_SIZE)
        return -1;
    copy_text(h->title, rom + 0x000, 12);
    copy_text(h->gameCode, rom + 0x00C, 4);
    copy_text(h->makerCode, rom + 0x010, 2);
    h->unitCode = rom[0x012];
    h->seedSelect = rom[0x013];
    h->capacity = rom[0x014];
    h->romVersion = rom[0x01E];
    h->autostart = rom[0x01F];
    read_binary(&h->arm9, rom + 0x020);
    read_binary(&h->arm7, rom + 0x030);
    h->fntOffset = hds_load_le32(rom + 0x040);
    h->fntSize = hds_load_le32(rom + 0x044);
    h->fatOffset = hds_load_le32(rom + 0x048);
    h->fatSize = hds_load_le32(rom + 0x04C);
    h->arm9OverlayOffset = hds_load_le32(rom + 0x050);
    h->arm9OverlaySize = hds_load_le32(rom + 0x054);
    h->arm7OverlayOffset = hds_load_le32(rom + 0x058);
    h->arm7OverlaySize = hds_load_le32(rom + 0x05C);
    h->romCtrlNormal = hds_load_le32(rom + 0x060);
    h->romCtrlKey1 = hds_load_le32(rom + 0x064);
    h->iconOffset = hds_load_le32(rom + 0x068);
    h->secureAreaCrc = hds_load_le16(rom + 0x06C);
    h->secureAreaDelay = hds_load_le16(rom + 0x06E);
    h->usedRomSize = hds_load_le32(rom + 0x080);
    h->headerSize = hds_load_le32(rom + 0x084);
    h->logoCrc = hds_load_le16(rom + 0x15C);
    h->headerCrc = hds_load_le16(rom + 0x15E);
    h->logoCrcComputed = hds_crc16(0xFFFF, rom + 0x0C0, 0x9C);
    h->headerCrcComputed = hds_crc16(0xFFFF, rom, 0x15E);
    return 0;
}

int hds_header_valid(const HdsCartHeader *h) { return h->headerCrc == h->headerCrcComputed; }

int hds_header_logo_ok(const HdsCartHeader *h) { return h->logoCrc == HDS_LOGO_CRC; }
