// HarissaDS - the receive side and the link to other consoles (hds_air.h). Part of hds_wifi.cpp, included there once.
//
// GBATEK "DS Wireless Communications" for the RX buffer, its header, the filters and the multiplay exchange. Where it is
// silent this follows the model of melonDS 1.1 (studied, not copied) observed on hardware: the RX filter bits, the reply's
// place in its slot, the empty reply of a client with nothing armed, W_US_COUNT set from the host's beacons.

#define MK_RX_START 4
#define MK_RX_END 5
#define MK_HORIZON 6
#define MK_TICK 7
#define MK_REPLY 8
#define MK_POLL 9
#define MK_HOLD 10   // a frame waits for the silence promised to the clients to end

static const u8 s_macCmd[6] = { 0x03, 0x09, 0xBF, 0x00, 0x00, 0x00 };
static const u8 s_macReply[6] = { 0x03, 0x09, 0xBF, 0x00, 0x00, 0x10 };
static const u8 s_macAck[6] = { 0x03, 0x09, 0xBF, 0x00, 0x00, 0x03 };

static int mac_is(const HdsWifi *w, u32 reg, const u8 *mac)   // W_MACADDR / W_BSSID against an address
{
    return IO(reg) == hds_load_le16(mac) && IO(reg + 2) == hds_load_le16(mac + 2) && IO(reg + 4) == hds_load_le16(mac + 4);
}

static void mac_put(const HdsWifi *w, u32 reg, u8 *mac)
{
    hds_store_le16(mac, IO(reg));
    hds_store_le16(mac + 2, IO(reg + 2));
    hds_store_le16(mac + 4, IO(reg + 4));
}

static int link_heard(const HdsWifiLink *l, const u8 *mac)
{
    int i;
    for (i = 0; i < l->nHeard; i++)
        if (!memcmp(l->heard[i], mac, 6)) return 1;
    return 0;
}

static void link_hear(HdsWifiLink *l, const HdsAirFrame *f)
{
    if (f->len < 16 || link_heard(l, f->data + 10)) return;
    if (l->nHeard == HEARD)
    {
        memmove(l->heard[0], l->heard[1], 6 * (HEARD - 1));
        l->nHeard--;
    }
    memcpy(l->heard[l->nHeard++], f->data + 10, 6);
}

// The channel the RF chip is tuned to, from the firmware's tables (GBATEK "DS Firmware Wifi Calibration Data");
// 0: none of them, or a firmware without tables.
static int link_channel(HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    const u8 *fw = ds->firmware;
    int i;
    if (!fw) return 0;
    if (fw[0x40] == 3)
    {
        const u8 *t = fw + 0xCE + fw[0x42];
        t += 1 + t[0] * 15;   // the baseband's two tables come first
        if (t + 30 > fw + 0x1FE || t[1] == t[2]) return 0;
        for (i = 0; i < 14; i++)
            if (w->rf[t[0] & 0x3F] == t[1 + i] && w->rf[t[15] & 0x3F] == t[16 + i]) return i + 1;
        return 0;
    }
    fw += 0xF2;
    if (!memcmp(fw, fw + 6, 6)) return 0;
    for (i = 0; i < 14; i++)
    {
        const u8 *p = fw + i * 6;
        if (w->rf[(p[2] >> 2) & 0x1F] == (p[0] | (u32)p[1] << 8 | (u32)(p[2] & 3) << 16) &&
            w->rf[(p[5] >> 2) & 0x1F] == (p[3] | (u32)p[4] << 8 | (u32)(p[5] & 3) << 16)) return i + 1;
    }
    return 0;
}

static int link_listening(const HdsWifi *w)
{
    return !(IO(0x03C) & 0x0200) && !w->powerUp && (IO(0x030) & 0x8000) && (IO(0x050) & 0x1FFE) != (IO(0x052) & 0x1FFE);
}

static void link_note(HdsDs *ds, int type, u64 time, u32 ahead)   // a message without a frame
{
    HdsWifiLink *l = ds->wifiLink;
    l->tx.type = (u8)type;
    l->tx.channel = 0;
    l->tx.rate2 = 1;
    l->tx.aid = l->aid;
    l->tx.len = 0;
    l->tx.time = time;
    l->tx.ahead = ahead;
    l->air.send(l->air.user, &l->tx);
}

static void link_emit(HdsDs *ds, int type, u64 time)   // l->tx with data and length set
{
    HdsWifiLink *l = ds->wifiLink;
    memset(l->tx.data + l->tx.len - 4, 0, 4);
    l->tx.type = (u8)type;
    l->tx.channel = (u8)link_channel(ds);
    l->tx.aid = l->aid;
    l->tx.time = time;
    l->stats.sent[type]++;
    l->air.send(l->air.user, &l->tx);
}

// No host to follow, no clients any more; the partners are told.
static void link_stop(HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    int was = l->client || l->expect;
    l->client = 0;
    l->clients = l->expect = 0;
    l->rxState = RX_NONE;
    l->got = 0;
    l->replyNext = 16;
    l->gaps = 0;
    l->lastAckEnd = 0;
    l->nHeard = 0;
    l->seqSeen = -1;
    if (w->tx.slot >= SLOT_REPLY) w->tx.slot = -1;
    if (was) link_note(ds, HDS_AIR_UNLINK, hds_ds_air_time(ds), 0);
    l->aid = 0;
}

static void link_follow(HdsDs *ds, u64 now)   // l->rx accepts this console: from here on the host's clock
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    l->off += (s64)(l->rx.time - air_of(w, l, now));
    l->client = 1;
    l->aid = (u8)(l->rx.data[28] & 15);
    l->clients = l->expect = 0;
    memcpy(l->host, l->rx.data + 10, 6);
    l->horizon = l->rx.time + bytes_us(l->rx.rate2, l->rx.len);
    HDS_INFO("[wifi] joined a console, number %d", l->aid);
    link_note(ds, HDS_AIR_LINK, l->rx.time, 0);
}

// ---------------------------------------------------------------------------
// Receiver

static u32 rx_next(const HdsWifi *w, u32 a)
{
    a = (a + 2) & 0x1FFE;
    return a == (IO(0x052) & 0x1FFEu) ? IO(0x050) & 0x1FFEu : a;
}

static void rx_begin(HdsDs *ds, u64 now)   // l->rx starts coming in
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    u32 a = (u32)(IO(0x054) & 0x0FFF) << 1, i;
    int crop;
    if (hds_load_le16(l->rx.data) & 0x4000)
    {
        // WEP: the 4 bytes of its IV are not stored
        crop = (IO(0x0DA) >> 7) & 0x1FE;
        if (l->rx.len > 28) memmove(l->rx.data + 24, l->rx.data + 28, l->rx.len - 28);
    }
    else crop = (IO(0x0DA) & 0xFF) << 1;
    l->rxLen = l->rx.len > crop ? l->rx.len - (u32)crop : 0;
    for (i = 0; i < 6; i++) a = rx_next(w, a);
    IO(0x268) = (u16)(a >> 1);
    l->rxState = RX_DATA;
    l->rxAt = now + bytes_us(l->rx.rate2, l->rx.len);
    if (w->tx.slot < 0) set_status(w, 6);
    set_irq(ds, 1 << 6);
}

// Flags for the RX header, or -1: refused
static int rx_filter(HdsWifiLink *l, const HdsWifi *w, int *again)
{
    static const u8 bssidAt[4] = { 16, 4, 10, 0 };
    const u8 *d = l->rx.data;
    u16 fc = hds_load_le16(d), f = IO(0x0D0);
    int flags = 0x0010, sub = (fc >> 4) & 15, dir = (fc >> 8) & 3, seq;
    if (l->rxLen < 24) return -1;
    if (!(d[4] & 1) && !mac_is(w, 0x018, d + 4)) return -1;
    if ((fc & 0x4000) && !(IO(0x032) & 0x8000)) return -1;
    switch ((fc >> 2) & 3)
    {
    case 0:
        if (mac_is(w, 0x020, d + 16)) flags |= 0x8000;
        if (sub == 8)
        {
            if (!(flags & 0x8000) && !(f & 0x0001)) return -1;
            return flags | 1;
        }
        if ((sub <= 5 || (sub >= 10 && sub <= 12)) && !(flags & 0x8000) && !(f & 0x0600)) return -1;
        return flags;
    case 1:
        if (sub != 10) return -1;
        if (mac_is(w, 0x020, d + 4)) flags |= 0x8000;
        else if (!(f & 0x0800)) return -1;
        return flags | 5;
    case 3: return -1;
    }
    if (IO(0x0E0) & (1 << dir)) return -1;
    if (bssidAt[dir] && mac_is(w, 0x020, d + bssidAt[dir])) flags |= 0x8000;
    else if (!(f & 0x0800)) return -1;
    if ((fc & 0x0800) && !(f & 0x0001)) return -1;
    if (!memcmp(d + 16, s_macReply, 6)) flags |= sub == 5 ? 15 : 14;
    else if (!memcmp(d + 4, s_macCmd, 6))
    {
        seq = hds_load_le16(d + 22);
        *again = seq == l->seqSeen;
        l->seqSeen = seq;
        flags |= 12;
    }
    else if (!memcmp(d + 4, s_macAck, 6)) flags |= 13;
    else flags |= 8;
    switch (sub)
    {
    case 0: case 4: return flags;
    case 1: return (flags & 15) == 13 ? (f & 0x0080 ? flags : -1) : (flags & 15) == 14 || (f & 0x0002) ? flags : -1;
    case 2: return (flags & 15) == 12 || (f & 0x0004) ? flags : -1;
    case 3: return f & 0x0008 ? flags : -1;
    case 5: return f & ((flags & 15) == 15 ? 0x0100 : 0x0010) ? flags : -1;
    case 6: return f & 0x0020 ? flags : -1;
    case 7: return f & 0x0040 ? flags : -1;
    }
    return -1;
}

// The frame and its 12-byte header into the RX buffer; 0 when it meets the CPU's read cursor (then it is lost)
static int rx_store(HdsDs *ds, int flags)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    u32 head = (u32)(IO(0x054) & 0x0FFF) << 1, rd = (u32)(IO(0x05A) & 0x0FFF) << 1, a = head, i;
    for (i = 0; i < 6; i++) a = rx_next(w, a);
    for (i = 0; i < l->rxLen; i += 2)
    {
        ram16w(w, a, hds_load_le16(l->rx.data + i));
        a = rx_next(w, a);
        if (a == rd && i + 2 < l->rxLen) { l->stats.overflow++; return 0; }
    }
    ram16w(w, head, (u16)flags);
    head = rx_next(w, head);
    ram16w(w, head, 0x0040);
    head = rx_next(w, rx_next(w, head));
    ram16w(w, head, l->rx.rate2 ? 0x14 : 0x0A);
    head = rx_next(w, head);
    ram16w(w, head, (u16)l->rxLen);
    head = rx_next(w, head);
    ram16w(w, head, 0x4080);   // signal strength
    if (a & 2) a = rx_next(w, a);
    IO(0x054) = (u16)((a & ~3u) >> 1);
    l->stats.received++;
    set_irq(ds, 1 << 0);
    return 1;
}

static u64 frame_hash(const HdsWifi *w, u32 at, u32 len)   // (the sequence number at 22 is written when it is sent)
{
    u64 h = 0xCBF29CE484222325ull;
    u32 i;
    for (i = 0; i + 4 < len; i += 2)
        if (i != 22) h = (h ^ ram16(w, at + i)) * 0x100000001B3ull;
    return h;
}

static void link_armed(const HdsWifi *w, HdsWifiLink *l, u64 now)
{
    u32 a = (u32)(IO(0x094) & 0x0FFF) << 1;
    l->armAt = now;
    l->armHash = frame_hash(w, a + 12, ram16(w, a + 10) & 0x3FFF);
}

// Copies the frame whose TX header is at a into l->tx and gives it its sequence number
static void tx_copy(HdsWifi *w, HdsWifiLink *l, u32 a, u32 len, int rate2)
{
    u32 i;
    if (len > HDS_AIR_MAX) len = HDS_AIR_MAX;
    if (len < 4) len = 4;
    for (i = 0; i < len; i += 2) hds_store_le16(l->tx.data + i, ram16(w, a + 12 + i));
    l->tx.len = (u16)len;
    l->tx.rate2 = (u8)rate2;
    if (w->ram[(a + 4) & 0x1FFF]) l->tx.data[1] |= 8;   // sent before: retry bit
}

// A CMD for this console has come in: its answer, in its slot
static void link_answer(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    HdsWifiTx *t = &w->tx;
    u32 slotUs = hds_load_le16(l->rx.data + 24), mask = hds_load_le16(l->rx.data + 26), i, before = 0, pre = preamble_us(w, 1);
    if (IO(0x098) & 0x8000) ram16w(w, (u32)(IO(0x098) & 0x0FFF) << 1, 0x0001);   // the previous one went through
    IO(0x098) = IO(0x094);
    IO(0x094) = 0;
    memset(t, 0, sizeof(*t));
    t->slot = SLOT_EMPTY;
    t->rate2 = 1;
    t->len = 28;
    if (IO(0x098) & 0x8000)
    {
        t->addr = (u32)(IO(0x098) & 0x0FFF) << 1;
        i = ram16(w, t->addr + 10) & 0x3FFF;
        if (pre + i * 4 <= slotUs) { t->slot = SLOT_REPLY; t->len = i; }
    }
    if (t->slot == SLOT_REPLY)
    {
        u32 lead = (u32)(now - l->armAt);
        if (w->ram[(t->addr + 4) & 0x1FFF] == 0)
        {
            if (!(IO(0x194) & 4)) ram16w(w, t->addr + 12 + 22, (u16)(IO(0x210) << 4));
            IO(0x210) = (IO(0x210) + 1) & 0x0FFF;
        }
        tx_copy(w, l, t->addr, t->len, 1);
        w->ram[(t->addr + 4) & 0x1FFF] += w->ram[(t->addr + 4) & 0x1FFF] < 0xFF;
        w->ram[(t->addr + 5) & 0x1FFF] = 0;
        l->stats.armed++;
        if (lead < l->stats.armedMinUs) l->stats.armedMinUs = lead;
        if (frame_hash(w, t->addr + 12, t->len) != l->armHash) { l->stats.armedChanged++; lead |= 0x80000000u; }
        l->tx.ahead = lead;
    }
    else
    {
        u8 *d = l->tx.data;
        memset(d, 0, 28);
        hds_store_le16(d, 0x0158);
        hds_store_le16(d + 2, 0x00F0);
        mac_put(w, 0x020, d + 4);
        mac_put(w, 0x018, d + 10);
        memcpy(d + 16, s_macReply, 6);
        hds_store_le16(d + 22, (u16)(IO(0x210) << 4));
        l->tx.len = 28;
        l->tx.rate2 = 1;
        l->tx.ahead = 0;
    }
    link_emit(ds, HDS_AIR_REPLY, air_of(w, l, now));
    for (i = 1; i < l->aid; i++) before += (mask >> i) & 1;
    t->phase = TXP_SLOTWAIT;
    t->end = now + 16 + (slotUs + 10) * before + pre;
}

static void link_silent(HdsDs *ds, u64 now)   // the host need not wait for this console's reply
{
    link_note(ds, HDS_AIR_REPLY, air_of(&ds->wifi, ds->wifiLink, now), 0);
}

static void rx_finish(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    const u8 *d = l->rx.data;
    u16 fc = hds_load_le16(d);
    int again = 0, flags, stored = 0, asked = 0;
    l->rxState = RX_NONE;
    l->poll = now + POLL_US;
    if (w->tx.slot < 0)
    {
        if (IO(0x034) == 2 || (IO(0x03C) & 0x0200))
        {
            IO(0x034) = 0;   // the power-down waited for this frame
            set_status(w, 9);
        }
        else set_status(w, 1);
    }
    flags = rx_filter(l, w, &again);
    if (flags < 0) l->stats.filtered++;
    else stored = again || rx_store(ds, flags);
    if (l->client && l->rx.type == HDS_AIR_CMD)
    {
        asked = stored && (flags & 0x800F) == 0x800C && (hds_load_le16(d + 26) & (1 << l->aid)) && (IO(0x028) & 15) == l->aid;
        if (asked) link_answer(ds, now);
        else link_silent(ds, now);
    }
    else if (stored && (flags & 0x800F) == 0x8001)
    {
        // a beacon of this console's network sets W_US_COUNT
        w->usCount = (hds_load_le32(d + 24) | (u64)hds_load_le32(d + 28) << 32) + bytes_us(l->rx.rate2, l->rxLen) - 76;
        w->usAt = now;
    }
    if (l->client && ((fc & 0xFF) == 0xC0 || (fc & 0xFF) == 0xA0) && ((d[4] & 1) || mac_is(w, 0x018, d + 4)))
    {
        HDS_INFO("[wifi] the host ended the session");
        link_stop(ds);
    }
    fire_tx(ds, now);
}

// ---------------------------------------------------------------------------
// Transmitter side

static void link_promise(HdsWifiLink *l, u64 until) { if (until > l->promise) l->promise = until; }

static void link_send_tx(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    HdsWifiTx *t = &w->tx;
    u8 *d = l->tx.data;
    u64 at = air_of(w, l, now);
    u16 fc;
    tx_copy(w, l, t->addr, t->len, t->rate2);
    fc = hds_load_le16(d) & 0xFF;
    if (t->slot == 1) hds_store_le16(d + 26, t->clients);
    if (t->slot == 4)
    {
        u64 c = us_count(w, now);
        hds_store_le32(d + 24, (u32)c);
        hds_store_le32(d + 28, (u32)(c >> 32));
    }
    if (fc == 0x10 && !(d[4] & 1) && hds_load_le16(d + 26) == 0 && (d[28] & 15))
    {
        l->expect |= (u16)(1 << (d[28] & 15));   // a client accepted: it will follow this console's clock...
        l->clients |= (u16)(1 << (d[28] & 15));  // ...and a real one hears the very next CMD: its reply is waited for
        l->promise = at;
    }
    l->tx.ahead = 0;
    link_emit(ds, t->slot == 1 ? HDS_AIR_CMD : HDS_AIR_DATA, at);
    link_promise(l, at + bytes_us(t->rate2, t->len));
    if (t->slot == 1 && l->lastAckEnd) l->gap[l->gaps++ % GAPS] = (u32)(at - l->lastAckEnd);
    l->lastAckEnd = 0;
    if (l->client && (fc == 0xC0 || fc == 0xA0)) link_stop(ds);
}

static void link_send_ack(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    HdsWifiTx *t = &w->tx;
    u8 *d = l->tx.data;
    u64 at = air_of(w, l, now), end = now + bytes_us(t->rate2, 32), b = beacon_time(w);
    u32 ahead = 0;
    int i;
    if (!t->clients) return;
    memset(d, 0, 32);
    hds_store_le16(d, 0x0218);
    memcpy(d + 4, s_macAck, 6);
    mac_put(w, 0x020, d + 10);
    mac_put(w, 0x018, d + 16);
    hds_store_le16(d + 22, (u16)(IO(0x210) << 4));
    hds_store_le16(d + 24, (u16)((cmd_left(w, now) + 9) / 10));
    hds_store_le16(d + 26, t->clientFail);
    l->tx.len = 32;
    l->tx.rate2 = (u8)t->rate2;
    if (t->clientFail) ahead = preamble_us(w, t->rate2);
    else if (l->gaps >= 4)
    {
        // the shortest silence after the last exchanges, with a margin: how far the clients may run meanwhile
        ahead = 40000;
        for (i = 0; i < GAPS && i < l->gaps; i++) if (l->gap[i] < ahead) ahead = l->gap[i];
        ahead -= ahead / 8 + 500 < ahead ? ahead / 8 + 500 : ahead;
        if (b != NONE && b < end + ahead) ahead = b > end ? (u32)(b - end) : 0;
    }
    l->tx.ahead = ahead;
    link_emit(ds, HDS_AIR_ACK, at);
    l->promise = at + bytes_us(t->rate2, 32) + ahead;
    l->lastAckEnd = t->clientFail ? 0 : at + bytes_us(t->rate2, 32);
}

// The CMD is out: the clients' replies, each in its slot (this console's time stands still until they are here)
static void link_collect(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    u16 ask = w->tx.clients & l->clients;
    u64 at = now + 16 + preamble_us(w, w->tx.rate2);
    int i;
    l->got = ask ? l->air.replies(l->air.user, air_of(w, l, now), ask, l->reply) & ask : 0;
    for (i = 1; i < 16; i++)
    {
        l->replyAt[i] = at;
        if (w->tx.clients & (1 << i)) at += 10 + IO(0x0C4);
        if ((ask & ~l->got) & (1 << i)) l->stats.replyFails++;
    }
    l->replyNext = 1;
}

// ---------------------------------------------------------------------------
// The link's moments in next_moment / sync

static int link_reply_next(const HdsWifi *w, const HdsWifiLink *l)
{
    int i;
    if (w->tx.slot != 1 || w->tx.phase < TXP_REPLY || w->tx.phase > TXP_ACKDATA) return 16;
    for (i = l->replyNext; i < 16 && !(l->got & (1 << i)); i++) {}
    return i;
}

static void link_moment(const HdsWifi *w, const HdsWifiLink *l, u64 from, u64 *m, int *kind)
{
    u64 t;
    int i;
#define MOMENT(at, k) do { t = (at); if ((s64)(t - from) < 0) t = from; if (t < *m) { *m = t; *kind = (k); } } while (0)
    if (l->rxState == RX_DATA) MOMENT(l->rxAt, MK_RX_END);
    else if (l->rxState == RX_PENDING) { if (w->tx.slot < 0) MOMENT(l->rxAt, MK_RX_START); }
    else if ((i = link_reply_next(w, l)) < 16) MOMENT(l->replyAt[i], MK_REPLY);
    else if (l->client) MOMENT(clock_of(w, l, l->horizon), MK_HORIZON);
    else if (w->tx.slot < 0 && link_listening(w)) MOMENT(l->poll, MK_POLL);
    if (l->expect) MOMENT(clock_of(w, l, l->promise + TICK_US), MK_TICK);
    if (l->expect && w->tx.slot < 0 && (IO(0x0B6) & 0x1F) && (s64)(clock_of(w, l, l->promise) - from) > 0)
        MOMENT(clock_of(w, l, l->promise), MK_HOLD);
#undef MOMENT
}

static int link_tuned(HdsDs *ds)   // l->rx on this console's channel
{
    int c = link_channel(ds);
    return !c || !ds->wifiLink->rx.channel || c == ds->wifiLink->rx.channel;
}

static void link_missed(HdsDs *ds, u64 now)   // a host frame while this console does not listen
{
    HdsWifiLink *l = ds->wifiLink;
    l->stats.dropped++;
    l->rxState = RX_NONE;
    if (l->rx.type == HDS_AIR_CMD) link_silent(ds, now);
}

// This client has reached its horizon: on to the host's next message
static void link_fetch(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    while (l->client)
    {
        u64 air = air_of(w, l, now), at;
        int r = l->air.recv(l->air.user, air, 1, &l->rx);
        if (r < 0 || (r && l->rx.type == HDS_AIR_UNLINK))
        {
            HDS_INFO("[wifi] the host is gone");
            link_stop(ds);
            l->poll = now + POLL_US;
            return;
        }
        if (!r || l->rx.type == HDS_AIR_REPLY || l->rx.type == HDS_AIR_LINK) continue;
        if (l->rx.type == HDS_AIR_TICK)
        {
            l->horizon = l->rx.time + l->rx.ahead;
            if ((s64)(l->horizon - air) > 0) return;
            continue;
        }
        at = l->rx.time;
        if ((s64)(at - air) < 0)
        {
            l->stats.late++;
            if ((u32)(air - at) > l->stats.lateUs) l->stats.lateUs = (u32)(air - at);
            at = air;
        }
        link_hear(l, &l->rx);
        l->horizon = at + bytes_us(l->rx.rate2, l->rx.len);
        if (l->rx.type == HDS_AIR_CMD)
            l->horizon += 112 + (hds_load_le16(l->rx.data + 24) + 10u) * (u32)popcount16(hds_load_le16(l->rx.data + 26));
        else if (l->rx.type == HDS_AIR_ACK) l->horizon += l->rx.ahead;
        l->rxAt = clock_of(w, l, at);
        l->rxState = RX_PENDING;
        return;
    }
}

static void link_poll(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    const u8 *d = l->rx.data;
    l->poll = now + POLL_US;
    while (l->air.recv(l->air.user, air_of(w, l, now), 0, &l->rx) > 0)
    {
        u16 bit = (u16)(1 << (l->rx.aid & 15));
        if (l->rx.type == HDS_AIR_LINK) { l->clients |= bit; l->expect |= bit; HDS_INFO("[wifi] console %d joined", l->rx.aid); continue; }
        if (l->rx.type == HDS_AIR_UNLINK)
        {
            l->clients &= (u16)~bit;
            l->expect &= (u16)~bit;
            HDS_INFO("[wifi] console %d left", l->rx.aid);
            continue;
        }
        if (l->rx.type != HDS_AIR_DATA || l->rx.len < 28 || l->rx.len > HDS_AIR_MAX || !link_tuned(ds)) continue;   // (others' exchanges)
        link_hear(l, &l->rx);
        if ((hds_load_le16(d) & 0xFF) == 0x10 && mac_is(w, 0x018, d + 4) && hds_load_le16(d + 26) == 0 && (d[28] & 15) && l->rx.len >= 34)
            link_follow(ds, now);
        rx_begin(ds, now);
        return;
    }
}

static void link_event(HdsDs *ds, u64 now, int kind)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiLink *l = ds->wifiLink;
    switch (kind)
    {
    case MK_RX_START:
        if (link_listening(w) && link_tuned(ds) && l->rx.len >= 28) rx_begin(ds, now);
        else link_missed(ds, now);
        return;
    case MK_RX_END: rx_finish(ds, now); return;
    case MK_HORIZON: link_fetch(ds, now); return;
    case MK_TICK:
        {
            // a frame of its own needs a preamble first: that much silence is sure
            u64 air = air_of(w, l, now);
            u32 ahead = w->tx.slot < 0 ? 96 : 0;
            link_note(ds, HDS_AIR_TICK, air, ahead);
            l->promise = air + ahead;
        }
        return;
    case MK_REPLY:
        {
            int i = link_reply_next(w, l);
            l->replyNext = i + 1;
            l->rx = l->reply[i];
            if (link_listening(w) && l->rx.len >= 28) { link_hear(l, &l->rx); rx_begin(ds, now); }
        }
        return;
    case MK_POLL: link_poll(ds, now); return;
    case MK_HOLD: fire_tx(ds, now); return;
    }
}
