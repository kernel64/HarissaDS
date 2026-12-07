// HarissaDS - ARM9 maths unit: division and square root.
// GBATEK "DS Maths" (modes, overflow rules, busy times in bus cycles).
#include "hds_ds.h"

#include <string.h>

static void divide(HdsDs *ds)
{
    u32 mode = ds->divCnt & 3;
    s64 num = (s64)ds->divNumer, den = (s64)ds->divDenom;
    if (ds->divDenom == 0) ds->divCnt |= 0x4000;
    else ds->divCnt &= ~0x4000u;
    if (mode == 0)
    {
        s32 n = (s32)num, d = (s32)den;
        if (d == 0)
        {
            ds->divResult = (u64)(s64)(n < 0 ? 1 : -1) ^ 0xFFFFFFFF00000000ull;   // upper half inverted
            ds->divRem = (u64)(s64)n;
        }
        else if (n == (s32)0x80000000 && d == -1)
        {
            ds->divResult = (u64)(s64)(s32)0x80000000 ^ 0xFFFFFFFF00000000ull;
            ds->divRem = 0;
        }
        else
        {
            ds->divResult = (u64)(s64)(n / d);
            ds->divRem = (u64)(s64)(n % d);
        }
        return;
    }
    if (mode != 2) den = (s32)den;   // modes 1 and 3: 32-bit denominator
    if (den == 0)
    {
        ds->divResult = (u64)(num < 0 ? 1 : -1);
        ds->divRem = (u64)num;
    }
    else if (num == (s64)0x8000000000000000ull && den == -1)
    {
        ds->divResult = 0x8000000000000000ull;
        ds->divRem = 0;
    }
    else
    {
        ds->divResult = (u64)(num / den);
        ds->divRem = (u64)(num % den);
    }
}

static u32 isqrt64(u64 v)
{
    u64 r = 0, bit = 1ull << 62;
    while (bit > v) bit >>= 2;
    while (bit)
    {
        if (v >= r + bit)
        {
            v -= r + bit;
            r = (r >> 1) + bit;
        }
        else
            r >>= 1;
        bit >>= 2;
    }
    return (u32)r;
}

static void sqroot(HdsDs *ds)
{
    u64 v = ds->sqrtParam;
    if (!(ds->sqrtCnt & 1)) v &= 0xFFFFFFFFull;
    ds->sqrtResult = isqrt64(v);
}

static void start_div(HdsDs *ds)
{
    s64 now = hds_bus_time(ds, 0);
    divide(ds);
    if (ds->mathInstant) return;   // fast timing: never busy, no event (hds_ds_set_math_instant)
    ds->divCnt |= 0x8000;
    hds_sched_set(ds, HDS_EV_DIV, (now + ((ds->divCnt & 3) == 0 ? 18 : 34)) * 2);
}

static void start_sqrt(HdsDs *ds)
{
    s64 now = hds_bus_time(ds, 0);
    sqroot(ds);
    if (ds->mathInstant) return;
    ds->sqrtCnt |= 0x8000;
    hds_sched_set(ds, HDS_EV_SQRT, (now + 13) * 2);
}

void hds_math_event(HdsDs *ds, int ev)
{
    if (ev == HDS_EV_DIV) ds->divCnt &= ~0x8000u;
    else ds->sqrtCnt &= ~0x8000u;
}

static u64 *reg64(HdsDs *ds, u32 off)
{
    switch (off & ~7u)
    {
    case 0x290: return &ds->divNumer;
    case 0x298: return &ds->divDenom;
    case 0x2A0: return &ds->divResult;
    case 0x2A8: return &ds->divRem;
    case 0x2B8: return &ds->sqrtParam;
    }
    return 0;
}

u32 hds_math_read(HdsDs *ds, u32 addr, int size)
{
    u32 off = addr & 0xFFF, v;
    u64 *r;
    // busy flags clear when their time has passed, even if the event is not processed yet
    if (off == 0x280 || off == 0x2B0)
    {
        s64 now = hds_bus_time(ds, 0) * 2;
        if ((ds->divCnt & 0x8000) && now >= ds->evTime[HDS_EV_DIV]) ds->divCnt &= ~0x8000u;
        if ((ds->sqrtCnt & 0x8000) && now >= ds->evTime[HDS_EV_SQRT]) ds->sqrtCnt &= ~0x8000u;
    }
    if ((off & ~3u) == 0x280) v = ds->divCnt;
    else if ((off & ~3u) == 0x2B0) v = ds->sqrtCnt;
    else if ((off & ~3u) == 0x2B4) v = ds->sqrtResult;
    else if ((r = reg64(ds, off)) != 0) v = (u32)(*r >> ((off & 4) * 8));
    else v = 0;
    if (size == 4) return v;
    if (size == 2) return (v >> ((off & 2) * 8)) & 0xFFFF;
    return (v >> ((off & 3) * 8)) & 0xFF;
}

void hds_math_write(HdsDs *ds, u32 addr, u32 value, int size)
{
    u32 off = addr & 0xFFF;
    u64 *r;
    u32 sh = (off & 3) * 8, mask = size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu : 0xFFu;
    if ((off & ~3u) == 0x280)
    {
        ds->divCnt = (ds->divCnt & ~((mask << sh) & 3)) | ((value << sh) & 3 & (mask << sh));
        start_div(ds);
        return;
    }
    if ((off & ~3u) == 0x2B0)
    {
        ds->sqrtCnt = (ds->sqrtCnt & ~((mask << sh) & 1)) | ((value << sh) & 1 & (mask << sh));
        start_sqrt(ds);
        return;
    }
    r = reg64(ds, off);
    if (!r || (off & ~7u) == 0x2A0 || (off & ~7u) == 0x2A8) return;   // results are read-only
    {
        u32 bit = (off & 7) * 8;
        u64 m = (u64)mask << bit;
        *r = (*r & ~m) | (((u64)value << bit) & m);
    }
    if ((off & ~7u) == 0x2B8) start_sqrt(ds);
    else start_div(ds);
}
