// HarissaDS - Action Replay DS cheat engine. See hds_ards.h; semantics from
// GBATEK "DS Cart Cheat Action Replay DS".
#include "hds_ards.h"

#include <string.h>

#include "../ds/hds_ds.h"

u32 hds_dma_read(HdsDs *ds, int cpu, u32 addr, int size);
void hds_dma_write_mem(HdsDs *ds, int cpu, u32 addr, u32 v, int size);

// Memory through the ARM7's view (where the device hooks).
static u32 rd(HdsDs *ds, u32 a, int size) { return hds_dma_read(ds, 1, a, size); }
static void wr(HdsDs *ds, u32 a, u32 v, int size) { hds_dma_write_mem(ds, 1, a, v, size); }

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int hds_ards_parse(HdsArdsList *list, const char *text)
{
    const char *p = text;
    int added = 0;
    while (*p)
    {
        // one line: every 16 hex digits are a code, taken back when the line turns out to be text
        u32 w[2] = { 0, 0 };
        int digits = 0, comment = 0, other = 0, before = list->count;
        while (*p && *p != '\n')
        {
            int h = hexval(*p);
            if (*p == '#' || *p == ';') comment = 1;
            if (!comment)
            {
                if (h >= 0)
                {
                    w[digits / 8] = (w[digits / 8] << 4) | (u32)h;
                    if (++digits == 16)
                    {
                        if (list->count < HDS_ARDS_MAX_CODES)
                        {
                            list->code[list->count][0] = w[0];
                            list->code[list->count][1] = w[1];
                            list->count++;
                        }
                        w[0] = w[1] = 0;
                        digits = 0;
                    }
                }
                else if (h < 0 && *p != ' ' && *p != '\t' && *p != '\r' && *p != '-' && *p != ':')
                    other = 1;   // a name line, a game ID line with letters...
            }
            p++;
        }
        if (*p == '\n') p++;
        if (other) list->count = before;
        added += list->count - before;
    }
    return added;
}

static int compare(u32 type, u32 y, u32 v)
{
    switch (type)
    {
    case 0x3: return y > v;
    case 0x4: return y < v;
    case 0x5: return y == v;
    default: return y != v;   // 0x6
    }
}

void hds_ards_run(HdsDs *ds, HdsArdsList *list)
{
    u32 offset = 0, datareg = 0;
    // IF nesting: `depth` levels, `falseDepth` = levels whose condition failed (0 = executing)
    int depth = 0, falseDepth = 0;
    int loopStart = -1, savedDepth = 0, savedFalse = 0;
    u32 loopCount = 0;
    int i;
    for (i = 0; i < list->count; i++)
    {
        u32 a = list->code[i][0], b = list->code[i][1];
        u32 t = a >> 28, x = a & 0x0FFFFFFFu;
        int exec = falseDepth == 0;
        if (t == 0xD && (a >> 24) <= 0xD2)
        {
            // D0, D1, D2: not subject to the condition
            u32 sub = (a >> 24) & 0xF;
            if (sub == 0)   // ENDIF
            {
                if (depth > 0)
                {
                    if (falseDepth == depth) falseDepth = 0;
                    depth--;
                }
                continue;
            }
            // NEXT (D1) / NEXT + FLUSH (D2)
            if (loopStart >= 0 && loopCount > 0)
            {
                loopCount--;
                depth = savedDepth;
                falseDepth = savedFalse;
                i = loopStart;   // the loop body starts after the C0 line
                continue;
            }
            loopStart = -1;
            depth = savedDepth;
            falseDepth = savedFalse;
            if (sub == 2)
            {
                offset = 0;
                datareg = 0;
                depth = falseDepth = 0;
            }
            continue;
        }
        if (t >= 0x3 && t <= 0xA)
        {
            // IF: pushed even when not executing (its ENDIF still pops it)
            int ok = 0;
            depth++;
            if (exec)
            {
                u32 addr = x ? x : offset;   // v1.54: X = 0 uses the offset
                if (t <= 0x6) ok = compare(t, b, rd(ds, addr & ~3u, 4));
                else
                {
                    u32 v = (~(b >> 16) & 0xFFFF) & rd(ds, addr & ~1u, 2), y = b & 0xFFFF;
                    ok = compare(t - 4, y, v);
                }
                if (!ok) falseDepth = depth;
            }
            continue;
        }
        if (t == 0xC && ((a >> 24) & 0xF) == 5)
        {
            // C5: the counter always counts, then acts as an IF
            list->counter++;
            depth++;
            if (exec && (list->counter & (b & 0xFFFF)) != (b >> 16)) falseDepth = depth;
            continue;
        }
        if (t == 0xE)
        {
            // parameter bytes follow in the next ceil(b / 8) lines
            u32 n = b, k;
            int lines = (int)((n + 7) / 8);
            if (exec)
                for (k = 0; k < n; k++)
                {
                    int line = i + 1 + (int)(k / 8);
                    u32 word = line < list->count ? list->code[line][(k / 4) & 1] : 0;
                    wr(ds, x + offset + k, (word >> ((k & 3) * 8)) & 0xFF, 1);
                }
            i += lines;
            continue;
        }
        if (!exec) continue;
        switch (t)
        {
        case 0x0:
            if (a == 0) break;   // manual hook codes: nothing to do
            wr(ds, (x + offset) & ~3u, b, 4);
            break;
        case 0x1: wr(ds, (x + offset) & ~1u, b & 0xFFFF, 2); break;
        case 0x2: wr(ds, x + offset, b & 0xFF, 1); break;
        case 0xB: offset = rd(ds, (x + offset) & ~3u, 4); break;
        case 0xC:
            switch ((a >> 24) & 0xF)
            {
            case 0:   // FOR: Y + 1 passes; saves the condition state
                loopStart = i;
                loopCount = b;
                savedDepth = depth;
                savedFalse = falseDepth;
                break;
            case 4: offset = 0x023FE564u + (u32)i * 8; break;   // the code's address in the device's list
            case 6: wr(ds, b & ~3u, offset, 4); break;
            }
            break;
        case 0xD:
            switch ((a >> 24) & 0xF)
            {
            case 0x3: offset = b; break;
            case 0x4: datareg += b; break;
            case 0x5: datareg = b; break;
            case 0x6: wr(ds, (b + offset) & ~3u, datareg, 4); offset += 4; break;
            case 0x7: wr(ds, (b + offset) & ~1u, datareg & 0xFFFF, 2); offset += 2; break;
            case 0x8: wr(ds, b + offset, datareg & 0xFF, 1); offset += 1; break;
            case 0x9: datareg = rd(ds, (b + offset) & ~3u, 4); break;
            case 0xA: datareg = rd(ds, (b + offset) & ~1u, 2); break;
            case 0xB: datareg = rd(ds, b + offset, 1); break;
            case 0xC: offset += b; break;
            }
            break;
        case 0xF:
            {
                u32 k;
                for (k = 0; k < b; k++) wr(ds, x + k, rd(ds, offset + k, 1), 1);
            }
            break;
        }
    }
}
