// HarissaDS - save states (see hds_state.h).
//
// The visitor, the section markers and the run-length coding come from
// Harissa64 V2 (core/savestate/h64_state.cpp, same author), renamed and
// adapted: little-endian fields, a long-run code in the RLE, a checksum of
// the whole file, range checks on every value used as an index, and counts
// read in the verify pass so variable-sized sections verify too.
//
// This file holds the visitor primitives and the sections of the system
// itself (CPUs, memories, I/O, cartridge, SPI, RTC, scheduler); the video
// and sound units visit their own state (hds_gpu2d.cpp, hds_gpu3d.cpp with
// hds_gx_geom.cpp, hds_spu.cpp).
#include "hds_state.h"
#include "../common/hds_mem.h"

#include <stdlib.h>
#include <string.h>

#include "../common/hds_endian.h"
#include "../common/hds_hash.h"
#include "../common/hds_log.h"
#include "../jit/hds_jit.h"
#include "hds_ds.h"
#include "hds_gpu.h"
#include "hds_spu.h"

#define HEADER_SIZE 36u        // magic, version, ROM size, ROM hash, BIOS hash, frames
#define MAX_SAVE_SIZE (16u << 20)

// ---------------------------------------------------------------------------
// Run-length coding

u32 hds_rle_bound(u32 size) { return size + size / 128 + 16; }

u32 hds_rle_encode(const u8 *in, u32 size, u8 *out)
{
    u32 i = 0, o = 0;
    while (i < size)
    {
        u32 run = 1;
        while (i + run < size && in[i + run] == in[i]) run++;
        if (run >= 130)
        {
            out[o++] = 255;
            hds_ref_store_le32(out + o, run);
            o += 4;
            out[o++] = in[i];
            i += run;
        }
        else if (run >= 3)
        {
            out[o++] = (u8)(run + 125);
            out[o++] = in[i];
            i += run;
        }
        else
        {
            u32 start = i, n = 0;
            while (i < size && n < 128)
            {
                if (i + 2 < size && in[i] == in[i + 1] && in[i] == in[i + 2]) break;
                i++;
                n++;
            }
            out[o++] = (u8)(n - 1);
            memcpy(out + o, in + start, n);
            o += n;
        }
    }
    return o;
}

u32 hds_rle_decode(const u8 *in, u32 inSize, u8 *out, u32 outSize)
{
    u32 i = 0, o = 0;
    while (o < outSize)
    {
        u32 c, n;
        if (i >= inSize) return 0;
        c = in[i++];
        if (c < 128)
        {
            n = c + 1;
            if (n > inSize - i || n > outSize - o) return 0;
            memcpy(out + o, in + i, n);
            i += n;
        }
        else
        {
            if (c == 255)
            {
                if (inSize - i < 5) return 0;
                n = hds_ref_load_le32(in + i);
                i += 4;
                if (n < 130) return 0;
            }
            else
                n = c - 125;
            if (i >= inSize || n > outSize - o) return 0;
            memset(out + o, in[i++], n);
        }
        o += n;
    }
    return i;
}

// ---------------------------------------------------------------------------
// Visitor primitives

void hds_sio_fail(HdsStateIO *io, const char *reason)
{
    if (io->error) return;
    io->error = HDS_STATE_ERR_DATA;
    io->reason = reason;
}

static void nomem(HdsStateIO *io)
{
    if (io->error) return;
    io->error = HDS_STATE_ERR_NOMEM;
    io->reason = "out of memory";
}

static int reserve(HdsStateIO *io, u32 n)
{
    if (io->outSize + n > io->outCap)
    {
        u32 cap = io->outCap ? io->outCap : (1u << 20);
        u8 *p;
        while (cap < io->outSize + n) cap *= 2;
        p = (u8 *)realloc(io->out, cap);
        if (!p) { nomem(io); return 0; }
        io->out = p;
        io->outCap = cap;
    }
    return 1;
}

static u8 *scratch(HdsStateIO *io, u32 n)
{
    if (n > io->scratchSize)
    {
        u8 *p = (u8 *)realloc(io->scratch, n);
        if (!p) { nomem(io); return 0; }
        io->scratch = p;
        io->scratchSize = n;
    }
    return io->scratch;
}

void hds_sio_raw(HdsStateIO *io, void *bytes, u32 n)
{
    if (io->error) return;
    if (io->mode == HDS_SIO_SAVE)
    {
        if (!reserve(io, n)) return;
        memcpy(io->out + io->outSize, bytes, n);
        io->outSize += n;
        return;
    }
    if (n > io->size - io->pos) { hds_sio_fail(io, "truncated"); return; }
    if (io->mode == HDS_SIO_LOAD) memcpy(bytes, io->in + io->pos, n);
    io->pos += n;
}

// n-byte little-endian integer (n = 1..8). `always`: decoded in the verify pass too.
static void io_le(HdsStateIO *io, u64 *v, int n, int always)
{
    u8 b[8];
    int i;
    for (i = 0; i < n; i++) b[i] = (u8)(*v >> (8 * i));
    if (io->mode == HDS_SIO_SAVE)
    {
        hds_sio_raw(io, b, (u32)n);
        return;
    }
    if (io->error) return;
    if ((u32)n > io->size - io->pos) { hds_sio_fail(io, "truncated"); return; }
    memcpy(b, io->in + io->pos, (size_t)n);
    io->pos += (u32)n;
    if (io->mode == HDS_SIO_LOAD || always)
        for (*v = 0, i = n - 1; i >= 0; i--) *v = (*v << 8) | b[i];
}

void hds_sio_u8(HdsStateIO *io, u8 *v) { hds_sio_raw(io, v, 1); }
void hds_sio_u16(HdsStateIO *io, u16 *v) { u64 x = *v; io_le(io, &x, 2, 0); if (hds_sio_loading(io)) *v = (u16)x; }
void hds_sio_u32(HdsStateIO *io, u32 *v) { u64 x = *v; io_le(io, &x, 4, 0); if (hds_sio_loading(io)) *v = (u32)x; }
void hds_sio_u64(HdsStateIO *io, u64 *v) { u64 x = *v; io_le(io, &x, 8, 0); if (hds_sio_loading(io)) *v = x; }
void hds_sio_s16(HdsStateIO *io, s16 *v) { u16 x = (u16)*v; hds_sio_u16(io, &x); if (hds_sio_loading(io)) *v = (s16)x; }
void hds_sio_s32(HdsStateIO *io, s32 *v) { u32 x = (u32)*v; hds_sio_u32(io, &x); if (hds_sio_loading(io)) *v = (s32)x; }
void hds_sio_s64(HdsStateIO *io, s64 *v) { u64 x = (u64)*v; hds_sio_u64(io, &x); if (hds_sio_loading(io)) *v = (s64)x; }
void hds_sio_int(HdsStateIO *io, int *v) { u32 x = (u32)*v; hds_sio_u32(io, &x); if (hds_sio_loading(io)) *v = (int)(s32)x; }

void hds_sio_u16s(HdsStateIO *io, u16 *v, u32 n) { u32 i; for (i = 0; i < n; i++) hds_sio_u16(io, &v[i]); }
void hds_sio_u32s(HdsStateIO *io, u32 *v, u32 n) { u32 i; for (i = 0; i < n; i++) hds_sio_u32(io, &v[i]); }
void hds_sio_s32s(HdsStateIO *io, s32 *v, u32 n) { u32 i; for (i = 0; i < n; i++) hds_sio_s32(io, &v[i]); }
void hds_sio_ints(HdsStateIO *io, int *v, u32 n) { u32 i; for (i = 0; i < n; i++) hds_sio_int(io, &v[i]); }

void hds_sio_range(HdsStateIO *io, int *v, int lo, int hi)
{
    u64 x = (u32)*v;
    io_le(io, &x, 4, 1);
    if (io->error) return;
    if (io->mode != HDS_SIO_SAVE && ((s32)(u32)x < lo || (s32)(u32)x > hi)) { hds_sio_fail(io, "value out of range"); return; }
    if (io->mode == HDS_SIO_LOAD) *v = (int)(s32)(u32)x;
}

void hds_sio_count(HdsStateIO *io, u32 *v, u32 max)
{
    u64 x = *v;
    io_le(io, &x, 4, 1);
    if (io->error) return;
    if (x > max) { hds_sio_fail(io, "count out of range"); return; }
    *v = (u32)x;
}

void hds_sio_marker(HdsStateIO *io, const char *tag)
{
    u8 b[4];
    memcpy(b, tag, 4);
    if (io->mode == HDS_SIO_SAVE) { hds_sio_raw(io, b, 4); return; }
    if (io->error) return;
    if (4 > io->size - io->pos || memcmp(io->in + io->pos, tag, 4))
    {
        HDS_WARN("[state] section %.4s expected", tag);
        hds_sio_fail(io, "section missing");
        return;
    }
    io->pos += 4;
}

// A large block: size, coded length, run-length coded bytes.
void hds_sio_block(HdsStateIO *io, u8 *data, u32 size)
{
    u32 stored = size, coded = 0;
    if (io->error) return;
    if (io->mode == HDS_SIO_SAVE)
    {
        u32 at;
        if (!reserve(io, 8 + (io->raw ? size : hds_rle_bound(size)))) return;
        hds_ref_store_le32(io->out + io->outSize, size);
        at = io->outSize + 4;
        if (io->raw)
        {
            // raw state: the bytes as they are, the length with bit 31 set
            memcpy(io->out + at + 4, data, size);
            hds_ref_store_le32(io->out + at, size | 0x80000000u);
            io->outSize = at + 4 + size;
            return;
        }
        coded = hds_rle_encode(data, size, io->out + at + 4);
        hds_ref_store_le32(io->out + at, coded);
        io->outSize = at + 4 + coded;
        return;
    }
    hds_sio_count(io, &stored, 0xFFFFFFFFu);
    hds_sio_count(io, &coded, 0xFFFFFFFFu);
    if (io->error) return;
    if (io->raw && coded == (size | 0x80000000u))
    {
        // a raw state's block (HDS_STATE_RAW): nothing to decode in the verify pass
        if (size > io->size - io->pos) { hds_sio_fail(io, "bad block"); return; }
        if (io->mode == HDS_SIO_LOAD) memcpy(data, io->in + io->pos, size);
        io->pos += size;
        return;
    }
    if (stored != size || coded > io->size - io->pos) { hds_sio_fail(io, "bad block"); return; }
    if (io->mode == HDS_SIO_VERIFY)
    {
        data = scratch(io, size ? size : 1);
        if (!data) return;
    }
    if (hds_rle_decode(io->in + io->pos, coded, data, size) != coded) { hds_sio_fail(io, "bad block coding"); return; }
    io->pos += coded;
}

void hds_sio_words(HdsStateIO *io, u32 *data, u32 count)
{
    u8 *b;
    u32 i;
    if (io->error) return;
    if (count > 0x3FFFFFFFu) { hds_sio_fail(io, "block too large"); return; }
    if (io->mode == HDS_SIO_VERIFY)
    {
        hds_sio_block(io, 0, count * 4);   // decodes into the scratch buffer
        return;
    }
    b = scratch(io, count * 4 + 1);
    if (!b) return;
    if (io->mode == HDS_SIO_SAVE)
    {
        for (i = 0; i < count; i++) hds_ref_store_le32(b + i * 4, data[i]);
        hds_sio_block(io, b, count * 4);   // the save pass never decodes into the scratch buffer
        return;
    }
    hds_sio_block(io, b, count * 4);
    if (io->error) return;
    for (i = 0; i < count; i++) data[i] = hds_ref_load_le32(b + i * 4);
}

// ---------------------------------------------------------------------------
// The system's sections

// Buffers prepared between the verify and the load pass (sizes seen in verify).
struct LoadCtx
{
    u32 saveSize;
    int hasSecure;
    u8 *newSave;       // allocated when the size differs from the machine's
    u8 *newSecure;
    u8 *oldWifi;       // formats 1-3: the Wi-Fi region's byte storage (converted by hds_wifi_state_v3)
};

static void visit_cpu(HdsStateIO *io, HdsArm *c, const char *tag)
{
    HdsCp15 *p = &c->cp15;
    hds_sio_marker(io, tag);
    hds_sio_u32s(io, c->r, 16);
    hds_sio_u32(io, &c->cpsr);
    hds_sio_u32(io, &c->spsr);
    hds_sio_u32s(io, c->bankFiq, 7);
    hds_sio_u32s(io, c->bankUsr8, 5);
    hds_sio_u32s(io, c->bankR13, 6);
    hds_sio_u32s(io, c->bankR14, 6);
    hds_sio_u32s(io, c->bankSpsr, 6);
    hds_sio_range(io, &c->arch, 4, 5);
    hds_sio_s64(io, &c->cycles);
    hds_sio_int(io, &c->halted);
    hds_sio_int(io, &c->irqLine);
    hds_sio_u32(io, &p->control);
    hds_sio_u32s(io, p->cacheConfig, 2);
    hds_sio_u32(io, &p->writeBuffer);
    hds_sio_u32s(io, p->accessPerm, 2);
    hds_sio_u32s(io, p->region, 8);
    hds_sio_u32(io, &p->dtcmRegion);
    hds_sio_u32(io, &p->itcmRegion);
    hds_sio_u32s(io, p->cacheLockdown, 2);
    hds_sio_u32(io, &p->traceProcess);
    hds_sio_u32(io, &p->dtcmBase);
    hds_sio_u32(io, &p->dtcmSize);
    hds_sio_u32(io, &p->itcmSize);
    hds_sio_u32(io, &p->vectorBase);
    hds_sio_u32(io, &c->lastFetchAddr);
    hds_sio_u64(io, &c->instructions);
    hds_sio_int(io, &c->branched);
    // The ARM9 interlock register only means something while a stall is
    // pending (interlockCycles != 0): both readers, the interpreter's step
    // and the recompiler's IL_MEM check, test the count first. Once the
    // stall is consumed the interpreter leaves the last producer's register
    // there, the recompiler only stores it at exits with a pending stall, so
    // the stale value differs between them (and is unobservable). It is
    // saved as 0 then, which keeps states of both engines byte-identical.
    // Same layout as before: older states load unchanged.
    {
        int reg = c->interlockCycles ? c->interlockReg : 0;
        hds_sio_range(io, &reg, 0, 15);
        hds_sio_int(io, &c->interlockCycles);
        if (hds_sio_loading(io)) c->interlockReg = reg;
    }
}

static void visit_cpu_io(HdsStateIO *io, HdsCpuIo *c, const char *tag)
{
    int i;
    hds_sio_marker(io, tag);
    hds_sio_u32(io, &c->ime);
    hds_sio_u32(io, &c->ie);
    hds_sio_u32(io, &c->iflags);
    for (i = 0; i < 4; i++)
    {
        HdsTimer *t = &c->timer[i];
        hds_sio_u16(io, &t->reload);
        hds_sio_u16(io, &t->control);
        hds_sio_u16(io, &t->counter);
        hds_sio_s64(io, &t->base);
        hds_sio_int(io, &t->running);
    }
    for (i = 0; i < 4; i++)
    {
        HdsDma *d = &c->dma[i];
        hds_sio_u32(io, &d->sad);
        hds_sio_u32(io, &d->dad);
        hds_sio_u32(io, &d->cnt);
        hds_sio_u32(io, &d->fill);
        hds_sio_u32(io, &d->curSrc);
        hds_sio_u32(io, &d->curDst);
        hds_sio_u32(io, &d->curCount);
        hds_sio_int(io, &d->active);
    }
    hds_sio_u16(io, &c->ipcSync);
    hds_sio_u16(io, &c->ipcFifoCnt);
    hds_sio_int(io, &c->ipcFifoError);
    hds_sio_u32(io, &c->ipcLastRecv);
    hds_sio_u32s(io, c->sendFifo.data, 16);
    hds_sio_range(io, &c->sendFifo.head, 0, 15);
    hds_sio_range(io, &c->sendFifo.count, 0, 16);
    hds_sio_u16(io, &c->dispstat);
    hds_sio_u16(io, &c->keycnt);
    hds_sio_u16(io, &c->exmem);
    hds_sio_u8(io, &c->postflg);
}

static void visit_cart(HdsStateIO *io, HdsDs *ds, LoadCtx *ctx)
{
    HdsCart *c = &ds->cart;
    u32 saveSize = c->saveSize, hasSecure = c->secure != 0;
    hds_sio_marker(io, "CART");
    hds_sio_u32(io, &c->chipId);
    hds_sio_u16(io, &c->auxSpiCnt);
    hds_sio_u32(io, &c->romCtrl);
    hds_sio_raw(io, c->command, 8);
    hds_sio_u32(io, &c->dataPos);
    hds_sio_u32(io, &c->dataLen);
    hds_sio_block(io, c->data, sizeof(c->data));
    hds_sio_u32(io, &c->dataLatch);
    hds_sio_int(io, &c->dataReady);
    hds_sio_range(io, &c->cmdMode, 0, 2);
    // save chip: type, contents (its own size), protocol state
    hds_sio_count(io, &saveSize, MAX_SAVE_SIZE);
    hds_sio_range(io, &c->saveType, 0, 4);
    if (io->mode == HDS_SIO_VERIFY) ctx->saveSize = saveSize;
    if (saveSize)
    {
        u8 *buf = c->save;
        if (io->mode == HDS_SIO_LOAD && ctx->newSave) buf = ctx->newSave;
        hds_sio_block(io, buf, saveSize);
    }
    if (hds_sio_loading(io))
    {
        if (ctx->newSave || !saveSize)
        {
            free(c->save);
            c->save = ctx->newSave;
            ctx->newSave = 0;
        }
        c->saveSize = saveSize;
        c->saveDirty = saveSize != 0;   // the file must take the state's contents
    }
    hds_sio_u8(io, &c->saveCmd);
    hds_sio_u32(io, &c->saveAddr);
    hds_sio_u32(io, &c->savePos);
    hds_sio_u8(io, &c->saveStatus);
    hds_sio_u8(io, &c->auxData);
    hds_sio_u32(io, &c->saveIdx);
    // version 2: the chip's mode and its auto-detection (hds_save.h). A version 1
    // state keeps its chip as a fixed one (it had no auto-detection).
    if (io->version >= 2)
    {
        u32 detLen = c->detLen;
        hds_sio_range(io, &c->saveMode, 0, 2);
        hds_sio_range(io, &c->saveWidth, 0, 3);
        hds_sio_int(io, &c->saveFlashSure);
        hds_sio_int(io, &c->saveWrote02);
        hds_sio_u32(io, &c->saveHigh);
        hds_sio_u32(io, &c->saveMaxWrite);
        hds_sio_range(io, &c->detMask, 0, 0x0E);
        hds_sio_ints(io, c->detContig, 4);
        hds_sio_int(io, &c->detTransfers);
        hds_sio_u32(io, &c->detFirstN);
        hds_sio_u32(io, &c->detPrevN);
        hds_sio_raw(io, c->detPrev, 4);
        hds_sio_count(io, &detLen, sizeof(c->detBuf));
        hds_sio_raw(io, c->detBuf, detLen);
        if (hds_sio_loading(io)) c->detLen = detLen;
    }
    else if (hds_sio_loading(io))
    {
        c->saveMode = 1;   // HDS_SAVE_MODE_FIXED
        c->saveWidth = 0;
        c->saveFlashSure = c->saveWrote02 = 0;
        c->saveHigh = c->saveMaxWrite = 0;
        c->detMask = 0x0E;
        memset(c->detContig, 0, sizeof(c->detContig));
        c->detTransfers = 0;
        c->detFirstN = c->detPrevN = c->detLen = 0;
        memset(c->detPrev, 0, sizeof(c->detPrev));
    }
    // version 3: the infrared cartridges' controller (first byte of a transfer)
    if (io->version >= 3)
    {
        hds_sio_u8(io, &c->irCmd);
        hds_sio_u8(io, &c->irBusy);
    }
    else if (hds_sio_loading(io))
        c->irCmd = c->irBusy = 0;
    // KEY1 state, and the re-encrypted secure area (BIOS boot)
    hds_sio_words(io, c->key1, HDS_ARRAY_COUNT(c->key1));
    hds_sio_u32s(io, c->keycode, 3);
    hds_sio_count(io, &hasSecure, 1);
    if (io->mode == HDS_SIO_VERIFY) ctx->hasSecure = (int)hasSecure;
    if (hasSecure)
    {
        u8 *buf = c->secure;
        if (io->mode == HDS_SIO_LOAD && ctx->newSecure) buf = ctx->newSecure;
        hds_sio_block(io, buf, 0x4000);
    }
    if (hds_sio_loading(io) && (ctx->newSecure || !hasSecure))
    {
        free(c->secure);
        c->secure = ctx->newSecure;
        ctx->newSecure = 0;
    }
}

static void visit_spi(HdsStateIO *io, HdsSpi *s)
{
    hds_sio_marker(io, "SPI ");
    hds_sio_u16(io, &s->cnt);
    hds_sio_u8(io, &s->data);
    hds_sio_int(io, &s->first);
    hds_sio_u8(io, &s->fwCmd);
    hds_sio_u32(io, &s->fwAddr);
    hds_sio_u32(io, &s->fwPos);
    hds_sio_u8(io, &s->fwStatus);
    hds_sio_u8(io, &s->tscCmd);
    hds_sio_u16(io, &s->tscValue);
    hds_sio_int(io, &s->tscPos);
    hds_sio_u8(io, &s->pmIndex);
    hds_sio_int(io, &s->pmPos);
    hds_sio_raw(io, s->pmReg, 8);
}

static void visit_rtc(HdsStateIO *io, HdsDs *ds)
{
    HdsRtc *r = &ds->rtc;
    hds_sio_marker(io, "RTC ");
    hds_sio_u8(io, &r->io);
    hds_sio_int(io, &r->state);
    hds_sio_u8(io, &r->cmd);
    hds_sio_range(io, &r->bit, 0, 7);
    hds_sio_range(io, &r->byte, 0, 7);
    hds_sio_raw(io, r->buf, 8);
    hds_sio_u8(io, &r->status1);
    hds_sio_u8(io, &r->status2);
    hds_sio_raw(io, &r->alarm[0][0], 6);
    hds_sio_u8(io, &r->clockAdjust);
    hds_sio_u8(io, &r->freeReg);
    hds_sio_u32s(io, ds->rtcBase, 6);
}

// The firmware: as it is in memory when the SPI flash was written since it
// was set (user settings saved by a game), else only its hash, which must
// match the machine's (the same dump, or the same generated default). Most
// states then hold neither 256 KB of incompressible data nor the user's
// MAC address and nickname.
static void visit_firmware(HdsStateIO *io, HdsDs *ds)
{
    u32 written = ds->firmwareWritten ? 1u : 0u;
    hds_sio_count(io, &written, 1);
    if (written)
        hds_sio_block(io, ds->firmware, HDS_FIRMWARE_SIZE);
    else
    {
        u64 mine = hds_fnv1a64(HDS_FNV_BASIS, ds->firmware, HDS_FIRMWARE_SIZE), h = mine;
        io_le(io, &h, 8, 1);
        if (io->mode != HDS_SIO_SAVE && !io->error && h != mine)
        {
            io->error = HDS_STATE_ERR_BIOS;
            io->reason = "made with another firmware";
        }
    }
    if (hds_sio_loading(io))
    {
        ds->firmwareWritten = (int)written;
        ds->fwUserSel = 0;
    }
}

// Both screens (the last frame's picture, shown at once after a load), coded
// as colour planes: R, G, B of a 6-bit RGB picture run far better apart.
static void visit_screens(HdsStateIO *io, HdsDs *ds)
{
    const u32 px = 256 * 192 * 2;
    u8 *src = &ds->screen[0][0], *planes;
    u32 i;
    if (io->mode == HDS_SIO_VERIFY)
    {
        hds_sio_block(io, 0, px * 3);
        return;
    }
    planes = (u8 *)hds_malloc(px * 3);
    if (!planes) { nomem(io); return; }
    if (io->mode == HDS_SIO_SAVE)
        for (i = 0; i < px; i++)
        {
            planes[i] = src[i * 3];
            planes[px + i] = src[i * 3 + 1];
            planes[2 * px + i] = src[i * 3 + 2];
        }
    hds_sio_block(io, planes, px * 3);
    if (hds_sio_loading(io))
        for (i = 0; i < px; i++)
        {
            src[i * 3] = planes[i];
            src[i * 3 + 1] = planes[px + i];
            src[i * 3 + 2] = planes[2 * px + i];
        }
    free(planes);
}

static void visit(HdsStateIO *io, HdsDs *ds, LoadCtx *ctx)
{
    u32 nev = HDS_EV_COUNT;
    visit_cpu(io, &ds->arm9, "CPU9");
    visit_cpu(io, &ds->arm7, "CPU7");

    hds_sio_marker(io, "MEM ");
    hds_sio_block(io, ds->mainRam, HDS_MAIN_RAM_SIZE);
    hds_sio_block(io, ds->swram, HDS_SWRAM_SIZE);
    hds_sio_block(io, ds->wram7, HDS_WRAM7_SIZE);
    hds_sio_block(io, ds->itcm, HDS_ITCM_SIZE);
    hds_sio_block(io, ds->dtcm, HDS_DTCM_SIZE);
    visit_firmware(io, ds);
    hds_sio_block(io, ds->palette, HDS_PALETTE_SIZE);
    hds_sio_block(io, ds->oam, HDS_OAM_SIZE);
    hds_sio_block(io, ds->vram, HDS_VRAM_SIZE);
    if (io->version < 4)
    {
        // formats 1-3: the Wi-Fi region as 32 KB of bytes (converted after "SYS ", which has POWCNT2)
        if (!ctx->oldWifi) ctx->oldWifi = (u8 *)hds_malloc(0x8000);
        if (!ctx->oldWifi) { nomem(io); return; }
        hds_sio_block(io, ctx->oldWifi, 0x8000);
    }

    hds_sio_marker(io, "SYS ");
    hds_sio_u8(io, &ds->wramcnt);
    hds_sio_raw(io, ds->vramcnt, 9);
    hds_sio_u16(io, &ds->exmemcnt9);
    hds_sio_u16(io, &ds->powcnt1);
    hds_sio_u16(io, &ds->powcnt2);
    hds_sio_u16(io, &ds->biosprot);
    hds_sio_u16(io, &ds->haltcnt);
    hds_sio_u16(io, &ds->rcnt);
    hds_sio_u16(io, &ds->keys);
    hds_sio_int(io, &ds->touchDown);
    if (io->version >= 5) hds_sio_u16(io, &ds->wifiwaitcnt);
    else if (hds_sio_loading(io)) ds->wifiwaitcnt = 0x0030;   // formats 1-4: the value boot leaves
    hds_sio_int(io, &ds->touchX);
    hds_sio_int(io, &ds->touchY);
    hds_sio_u32(io, &ds->divCnt);
    hds_sio_u32(io, &ds->sqrtCnt);
    hds_sio_u64(io, &ds->divNumer);
    hds_sio_u64(io, &ds->divDenom);
    hds_sio_u64(io, &ds->divResult);
    hds_sio_u64(io, &ds->divRem);
    hds_sio_u64(io, &ds->sqrtParam);
    hds_sio_u32(io, &ds->sqrtResult);
    hds_sio_u32s(io, ds->io2dA, HDS_ARRAY_COUNT(ds->io2dA));
    hds_sio_u32s(io, ds->io2dB, HDS_ARRAY_COUNT(ds->io2dB));
    hds_sio_block(io, ds->io3d, sizeof(ds->io3d));
    hds_sio_block(io, ds->sound, sizeof(ds->sound));
    hds_sio_u16(io, &ds->vcount);
    hds_sio_range(io, &ds->line, 0, HDS_LINES - 1);
    hds_sio_int(io, &ds->inHblank9);
    hds_sio_int(io, &ds->inHblank7);
    hds_sio_s64(io, &ds->lineStart);
    hds_sio_u64(io, &ds->frames);
    hds_sio_int(io, &ds->frameDone);
    visit_screens(io, ds);

    visit_cpu_io(io, &ds->io9, "IO9 ");
    visit_cpu_io(io, &ds->io7, "IO7 ");
    visit_cart(io, ds, ctx);
    visit_spi(io, &ds->spi);
    visit_rtc(io, ds);
    if (io->version >= 4) hds_wifi_state(io, ds);
    else if (hds_sio_loading(io)) hds_wifi_state_v3(ds, ctx->oldWifi);

    hds_sio_marker(io, "SCHD");
    {
        u32 want = io->version >= 4 ? (u32)HDS_EV_COUNT : (u32)HDS_EV_WIFI;   // formats 1-3: no Wi-Fi event
        u32 i;
        if (io->mode == HDS_SIO_SAVE) nev = want;
        hds_sio_count(io, &nev, HDS_EV_COUNT);
        if (!io->error && nev != want) hds_sio_fail(io, "event count");
        for (i = 0; i < nev && i < HDS_EV_COUNT; i++) hds_sio_s64(io, &ds->evTime[i]);
        if (hds_sio_loading(io) && nev < HDS_EV_COUNT) ds->evTime[HDS_EV_WIFI] = 0x7FFFFFFFFFFFFFFFll;
    }
    hds_sio_s64(io, &ds->now);

    hds_gpu2d_state(io, ds);
    hds_gpu3d_state(io, ds);
    hds_spu_state(io, ds);
    hds_sio_marker(io, "END ");
}

// ---------------------------------------------------------------------------
// Header

static u64 rom_hash(const HdsDs *ds)
{
    const HdsCart *c = &ds->cart;
    u32 n = c->romSize < 0x200 ? c->romSize : 0x200;
    return c->rom ? hds_fnv1a64(HDS_FNV_BASIS, c->rom, n) : 0;
}

static u64 bios_hash(const HdsDs *ds)
{
    return hds_fnv1a64(hds_fnv1a64(HDS_FNV_BASIS, ds->bios9, HDS_BIOS9_SIZE), ds->bios7, HDS_BIOS7_SIZE);
}

static void write_header(HdsStateIO *io, HdsDs *ds)
{
    u8 magic[4] = { 'H', 'D', 'S', 'S' };
    u32 version = HDS_STATE_VERSION, romSize = ds->cart.romSize;
    u64 rh = rom_hash(ds), bh = bios_hash(ds), frames = ds->frames;
    hds_sio_raw(io, magic, 4);
    hds_sio_u32(io, &version);
    hds_sio_u32(io, &romSize);
    hds_sio_u64(io, &rh);
    hds_sio_u64(io, &bh);
    hds_sio_u64(io, &frames);
}

static int check_header(HdsDs *ds, const u8 *d, u32 size, u32 *version, int raw)
{
    if (size < HEADER_SIZE + 8 || memcmp(d, "HDSS", 4)) return HDS_STATE_ERR_FORMAT;
    *version = hds_ref_load_le32(d + 4);
    if (*version < 1 || *version > HDS_STATE_VERSION)
    {
        HDS_WARN("[state] format version %u, this build reads 1-%u", *version, HDS_STATE_VERSION);
        return HDS_STATE_ERR_VERSION;
    }
    if (!ds->cart.rom || hds_ref_load_le32(d + 8) != ds->cart.romSize || hds_ref_load_le64(d + 12) != rom_hash(ds))
        return HDS_STATE_ERR_ROM;
    if (hds_ref_load_le64(d + 20) != bios_hash(ds)) return HDS_STATE_ERR_BIOS;
    if (!raw && hds_fnv1a64(HDS_FNV_BASIS, d, size - 8) != hds_ref_load_le64(d + size - 8)) return HDS_STATE_ERR_CHECKSUM;
    return HDS_STATE_OK;
}

// ---------------------------------------------------------------------------

const char *hds_state_error(int code)
{
    switch (code)
    {
    case HDS_STATE_OK: return "ok";
    case HDS_STATE_ERR_NOMEM: return "out of memory";
    case HDS_STATE_ERR_FORMAT: return "not a HarissaDS save state";
    case HDS_STATE_ERR_VERSION: return "save state from a newer (or unknown) version";
    case HDS_STATE_ERR_ROM: return "save state made with another game";
    case HDS_STATE_ERR_BIOS: return "save state made with other BIOS or firmware files";
    case HDS_STATE_ERR_CHECKSUM: return "damaged save state (checksum)";
    case HDS_STATE_ERR_DATA: return "damaged or truncated save state";
    }
    return "unknown error";
}

int hds_state_save(HdsDs *ds, u8 **data, u32 *size)
{
    return hds_state_save_ex(ds, data, size, 0);
}

int hds_state_save_ex(HdsDs *ds, u8 **data, u32 *size, int flags)
{
    u32 cap = 0;
    *data = 0;
    return hds_state_save_buf(ds, data, &cap, size, flags);
}

int hds_state_save_buf(HdsDs *ds, u8 **buf, u32 *cap, u32 *size, int flags)
{
    HdsStateIO io;
    LoadCtx ctx;
    u8 *const given = *buf;
    *size = 0;
    if (!ds->gpu2d || !ds->gpu3d || !ds->spu) return HDS_STATE_ERR_DATA;   // never reset
    hds_gpu2d_sync(ds);   // the 2D worker's lines end first: its engine state is saved
    hds_gpu3d_sync(ds);   // the 3D worker's frame ends first: its buffers are saved
    memset(&io, 0, sizeof(io));
    memset(&ctx, 0, sizeof(ctx));
    io.out = given;       // the caller's buffer (grown with realloc when too small)
    io.outCap = given ? *cap : 0;
    io.mode = HDS_SIO_SAVE;
    io.version = HDS_STATE_VERSION;
    io.raw = (flags & HDS_STATE_RAW) != 0;
    write_header(&io, ds);
    visit(&io, ds, &ctx);
    if (!io.error && reserve(&io, 8))
    {
        hds_ref_store_le64(io.out + io.outSize, io.raw ? 0 : hds_fnv1a64(HDS_FNV_BASIS, io.out, io.outSize));
        io.outSize += 8;
    }
    free(io.scratch);
    // the buffer stays the caller's (moved by realloc, or still the one given) even on an error
    *buf = io.out;
    *cap = io.outCap;
    if (io.error)
    {
        if (!given)
        {
            free(io.out);
            *buf = 0;
            *cap = 0;
        }
        return io.error;
    }
    *size = io.outSize;
    if (!io.raw) HDS_INFO("[state] saved at frame %llu: %u bytes", (unsigned long long)ds->frames, io.outSize);
    return HDS_STATE_OK;
}

int hds_state_load(HdsDs *ds, const u8 *data, u32 size)
{
    return hds_state_load_ex(ds, data, size, 0);
}

int hds_state_load_ex(HdsDs *ds, const u8 *data, u32 size, int flags)
{
    HdsStateIO io;
    LoadCtx ctx;
    u32 version = 0;
    int err = check_header(ds, data, size, &version, (flags & HDS_STATE_RAW) != 0);
    if (err)
    {
        HDS_WARN("[state] rejected: %s", hds_state_error(err));
        return err;
    }
    // Verify everything first: a bad state leaves the machine as it was.
    memset(&io, 0, sizeof(io));
    memset(&ctx, 0, sizeof(ctx));
    io.mode = HDS_SIO_VERIFY;
    io.in = data;
    io.size = size - 8;
    io.pos = HEADER_SIZE;
    io.version = version;
    io.raw = (flags & HDS_STATE_RAW) != 0;
    if (!ds->gpu2d || !ds->gpu3d || !ds->spu)
    {
        // A machine never reset has no video / sound units yet (the first
        // reset allocates them) and no state worth keeping: reset it now.
        // Everything it sets is overwritten by the load pass.
        hds_ds_reset(ds, 1);
        if (!ds->gpu2d || !ds->gpu3d || !ds->spu) return HDS_STATE_ERR_NOMEM;
    }
    visit(&io, ds, &ctx);
    if (!io.error && io.pos != io.size) hds_sio_fail(&io, "trailing data");
    if (io.error)
    {
        HDS_WARN("[state] rejected: %s", io.reason ? io.reason : hds_state_error(io.error));
        free(io.scratch);
        free(ctx.oldWifi);
        return io.error;
    }
    // Buffers whose size the state decides
    if (ctx.saveSize && ctx.saveSize != ds->cart.saveSize)
    {
        ctx.newSave = (u8 *)hds_malloc(ctx.saveSize);
        if (!ctx.newSave) { free(io.scratch); free(ctx.oldWifi); return HDS_STATE_ERR_NOMEM; }
    }
    if (ctx.hasSecure && !ds->cart.secure)
    {
        ctx.newSecure = (u8 *)hds_malloc(0x4000);
        if (!ctx.newSecure) { free(ctx.newSave); free(io.scratch); free(ctx.oldWifi); return HDS_STATE_ERR_NOMEM; }
    }

    io.mode = HDS_SIO_LOAD;
    io.pos = HEADER_SIZE;
    hds_gpu2d_sync(ds);   // VRAM and the 2D state are overwritten: the 2D worker's lines end first
    hds_gpu3d_sync(ds);   // VRAM and the 3D buffers are overwritten: the 3D worker's frame ends first
    visit(&io, ds, &ctx);
    free(io.scratch);
    free(ctx.newSave);
    free(ctx.newSecure);
    free(ctx.oldWifi);
    if (io.error)
    {
        // cannot happen after the verify pass
        HDS_ERROR("[state] load failed after verify: %s", io.reason ? io.reason : "?");
        return io.error;
    }

    // Derived state
    hds_gpu2d_sync(ds);
    hds_vram_remap(ds);
    hds_mem_init(ds);          // bus callbacks, code fetch cache invalidated
    hds_fetch_invalidate(ds);
    ds->evDirty = 1;
    // Recompiler: the state replaces the code the blocks came from and may
    // change the memory map (TCM, WRAMCNT, VRAM): refill the fast pages and
    // drop every block (no-op on a CPU without a recompiler attached).
    hds_jit_remap(&ds->arm9);
    hds_jit_remap(&ds->arm7);
    if (!io.raw) HDS_INFO("[state] loaded: frame %llu", (unsigned long long)ds->frames);
    return HDS_STATE_OK;
}
