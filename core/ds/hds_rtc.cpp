// HarissaDS - real-time clock (Seiko S-35180 on a 3-wire serial bus at
// 4000138h). GBATEK "DS Real-Time Clock (RTC)". Bits go LSB first; the
// command byte's fixed code tells its bit order. The time starts at the
// configured date (deterministic, 2000-01-01 00:00:00 by default) and
// advances with emulated time; a player may keep it at the host's time
// (hds_rtc_sync, after a proposal by CAscalhowhyn, issue #21).
#include "hds_ds.h"

#include <string.h>

#define RTC_BUS_HZ 33513982

static u8 bcd(u32 v) { return (u8)(((v / 10) << 4) | (v % 10)); }

static int days_in_month(u32 y, u32 m)
{
    static const u8 d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && (y % 4) == 0) return 29;   // 2000-2099
    return d[m - 1];
}

// Current date/time into buf (y, m, d, dow, h, min, s), BCD.
static void now_bcd(HdsDs *ds, u8 *buf)
{
    u64 secs = (u64)(hds_bus_time(ds, 1) / RTC_BUS_HZ);
    u32 y = ds->rtcBase[0], mo = ds->rtcBase[1], d = ds->rtcBase[2];
    u64 t = ds->rtcBase[3] * 3600ull + ds->rtcBase[4] * 60ull + ds->rtcBase[5] + secs;
    u32 days = (u32)(t / 86400), sod = (u32)(t % 86400), dow;
    u32 total = 0, yy;
    // day of week: days since 2000-01-01 (a Saturday); 0 = Sunday ... 6 = Saturday
    for (yy = 2000; yy < y; yy++) total += (yy % 4) ? 365 : 366;
    {
        u32 mm;
        for (mm = 1; mm < mo; mm++) total += (u32)days_in_month(y, mm);
    }
    total += d - 1 + days;
    while (days--)
    {
        if (++d > (u32)days_in_month(y, mo))
        {
            d = 1;
            if (++mo > 12) { mo = 1; y++; }
        }
    }
    dow = (total + 6) % 7;
    buf[0] = bcd(y % 100);
    buf[1] = bcd(mo);
    buf[2] = bcd(d);
    buf[3] = (u8)dow;
    {
        u32 h = sod / 3600;
        buf[4] = bcd((ds->rtc.status1 & 2) ? h : h % 12);
        if (h >= 12) buf[4] |= 0x40;
    }
    buf[5] = bcd((sod / 60) % 60);
    buf[6] = bcd(sod % 60);
}

// Seconds since 2000-01-01 00:00:00 (dates of 2000-2099), and back.
static s64 date_to_secs(const u32 *t)
{
    s64 days = 0;
    u32 i;
    for (i = 2000; i < t[0]; i++) days += (i % 4) ? 365 : 366;
    for (i = 1; i < t[1]; i++) days += days_in_month(t[0], i);
    days += (s64)t[2] - 1;
    return days * 86400 + (s64)t[3] * 3600 + (s64)t[4] * 60 + t[5];
}

static void secs_to_date(s64 secs, u32 *t)
{
    u32 days = (u32)(secs / 86400), sod = (u32)(secs % 86400);
    t[0] = 2000;
    while (days >= ((t[0] % 4) ? 365u : 366u)) { days -= (t[0] % 4) ? 365u : 366u; t[0]++; }
    t[1] = 1;
    while (days >= (u32)days_in_month(t[0], t[1])) { days -= (u32)days_in_month(t[0], t[1]); t[1]++; }
    t[2] = days + 1;
    t[3] = sod / 3600;
    t[4] = (sod / 60) % 60;
    t[5] = sod % 60;
}

void hds_rtc_now(HdsDs *ds, u32 *ymdhms)
{
    secs_to_date(date_to_secs(ds->rtcBase) + hds_bus_time(ds, 1) / RTC_BUS_HZ, ymdhms);
}

int hds_rtc_sync(HdsDs *ds, const u32 *ymdhms, int aheadOk)
{
    s64 run = hds_bus_time(ds, 1) / RTC_BUS_HZ, want, diff;
    if (ymdhms[0] < 2000 || ymdhms[0] > 2099 || ymdhms[1] < 1 || ymdhms[1] > 12 || ymdhms[2] < 1 || ymdhms[2] > 31) return 0;
    want = date_to_secs(ymdhms) - run;   // the power-on date is saved in states: a state goes on from its own time elsewhere
    diff = want - date_to_secs(ds->rtcBase);
    if (want < 0 || (diff >= -1 && diff <= 1) || (diff < 0 && aheadOk)) return 0;
    secs_to_date(want, ds->rtcBase);
    return 1;
}

void hds_rtc_reset(HdsDs *ds)
{
    HdsRtc *r = &ds->rtc;
    memset(r, 0, sizeof(*r));
    r->status1 = 0x02;   // 24-hour mode
}

static int param_len(u8 cmd)
{
    switch (cmd)
    {
    case 2: return 7;
    case 6: return 3;
    case 1: case 5: return 3;
    default: return 1;
    }
}

static u8 reverse8(u8 v)
{
    u8 r = 0;
    int i;
    for (i = 0; i < 8; i++) if (v & (1 << i)) r |= (u8)(0x80 >> i);
    return r;
}

static void command_start(HdsDs *ds)
{
    HdsRtc *r = &ds->rtc;
    u8 c = r->cmd;
    if ((c & 0x0F) != 0x06) c = reverse8(c);   // MSB-first command
    r->cmd = c;
    r->byte = 0;
    memset(r->buf, 0, sizeof(r->buf));
    if (c & 0x80)
    {
        switch ((c >> 4) & 7)
        {
        case 0:
            r->buf[0] = r->status1;
            r->status1 &= 0x0F;   // flags clear on read
            break;
        case 4: r->buf[0] = r->status2; break;
        case 2: now_bcd(ds, r->buf); break;
        case 6: { u8 t[7]; now_bcd(ds, t); r->buf[0] = t[4]; r->buf[1] = t[5]; r->buf[2] = t[6]; } break;
        case 1: memcpy(r->buf, r->alarm[0], 3); break;
        case 5: memcpy(r->buf, r->alarm[1], 3); break;
        case 3: r->buf[0] = r->clockAdjust; break;
        case 7: r->buf[0] = r->freeReg; break;
        }
    }
}

static void param_written(HdsDs *ds)
{
    HdsRtc *r = &ds->rtc;
    u8 v = r->buf[r->byte];
    switch ((r->cmd >> 4) & 7)
    {
    case 0:
        if (v & 1) { hds_rtc_reset(ds); return; }
        r->status1 = (u8)((r->status1 & 0xF1) | (v & 0x0E));
        break;
    case 4: r->status2 = v; break;
    case 1: if (r->byte < 3) r->alarm[0][r->byte] = v; break;
    case 5: if (r->byte < 3) r->alarm[1][r->byte] = v; break;
    case 3: r->clockAdjust = v; break;
    case 7: r->freeReg = v; break;
    default: break;   // date/time writes: the clock keeps its emulated time (not settable yet)
    }
}

void hds_rtc_write(HdsDs *ds, u8 value)
{
    HdsRtc *r = &ds->rtc;
    u8 old = r->io;
    int cs = value & 4, sck = value & 2;
    // keep the data bit we drive when the CPU reads
    r->io = (u8)((value & 0x76) | ((value & 0x10) ? (value & 1) : (old & 1)));
    if (!cs)
    {
        r->state = 0;
        return;
    }
    if (!(old & 4))
    {
        // chip select raised: a new command follows
        r->state = 1;
        r->bit = 0;
        r->cmd = 0;
        return;
    }
    if ((old & 2) && !sck)
    {
        // falling edge: a read command outputs its next bit (GBATEK "DS
        // Real-Time Clock": data is output on, or right after, the falling
        // edge; the CPU may read it while /SCK is low or after raising it)
        if (r->state == 2 && (r->cmd & 0x80) && r->byte < param_len((r->cmd >> 4) & 7))
            r->io = (u8)((r->io & ~1) | ((r->buf[r->byte] >> r->bit) & 1));
        return;
    }
    if ((old & 2) || !sck) return;   // rising clock edges: the bit is clocked
    if (r->state == 1)
    {
        if (value & 1) r->cmd |= (u8)(1 << r->bit);
        if (++r->bit == 8)
        {
            command_start(ds);
            r->state = 2;
            r->bit = 0;
        }
        return;
    }
    if (r->state != 2 || r->byte >= param_len((r->cmd >> 4) & 7)) return;
    if (r->cmd & 0x80) {}   // (output at the falling edge before)
    else if (value & 1)
        r->buf[r->byte] |= (u8)(1 << r->bit);
    if (++r->bit == 8)
    {
        if (!(r->cmd & 0x80)) param_written(ds);
        r->bit = 0;
        r->byte++;
    }
}

u8 hds_rtc_read(HdsDs *ds)
{
    return ds->rtc.io;
}
