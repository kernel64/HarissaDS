// HarissaDS - one console's end of a link to another console (hds_link.h). The rules are phase 1's (platform/host/hds_mp.cpp
// then; docs/WIRELESS_PLAN.md section 11): a frame reaches the other console `delay` air microseconds after it started; in
// strict mode a console waits until the other has passed that moment; a client that follows its host runs only as far as
// the host has promised to send nothing; a host waits for the reply of a client it has just accepted.
#include "hds_link.h"
#include "../common/hds_log.h"
#include <stdlib.h>
#include <string.h>

enum { M_HELLO = 1, M_STATUS, M_FRAME, M_REPLY, M_BYE };
enum { W_HOST_FRAME, W_CLOCK, W_REPLY, W_FRAME_END };
#define QN 64          // frames waiting for this console
#define RN 16          // replies waiting for this host
#define HOLD_US 300000 // a frame that waited this long past its moment is dropped (a sleeping console's)
#define HELLO_LEN 61
#define STATUS_LEN 21
#define FRAME_HEAD 18
#define REALIGN_US 4000

struct LinkStatus
{
    u64 at;           // air time reached
    u32 done;         // DS frames finished (strict mode)
    u8 parked;        // at a frame's end / paused
    u8 over;          // finished
    u8 joined;        // follows the other / is followed
    u8 deciding;      // a client that has just read the host's answer to its association request
    u8 paused;        // (loose mode) the player paused it
    u32 answersSent;  // host: association answers sent
    u32 answersRead;  // client: those read
};

struct HdsLink
{
    HdsLinkIo io;
    HdsAir air;
    int strict;
    u64 delay;
    HdsLinkHello me_hello, peer_hello;
    int state;
    const char *why;
    LinkStatus me, told, peer;
    HdsAirFrame *in, *rep;
    u32 inHead, inCount, repHead, repCount;
    u64 granted;      // as a host: air time up to which a following client may run
    s64 off;          // this console's air time = the other's - off (loose mode, the console with the higher MAC)
    int translate;
    double timeout, lastNews, lastSent;
    HdsLinkStats st;
    u32 got;                          // bytes of the message being received
    u8 buf[3 + HDS_LINK_MSG_MAX];
    u8 msg[3 + HDS_LINK_MSG_MAX];
};

static void put16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put32(u8 *p, u32 v) { put16(p, v); put16(p + 2, v >> 16); }
static void put64(u8 *p, u64 v) { put32(p, (u32)v); put32(p + 4, (u32)(v >> 32)); }
static u32 get16(const u8 *p) { return p[0] | (u32)p[1] << 8; }
static u32 get32(const u8 *p) { return get16(p) | get16(p + 2) << 16; }
static u64 get64(const u8 *p) { return get32(p) | (u64)get32(p + 4) << 32; }

static void broken(HdsLink *k, const char *why)
{
    if (k->state < 0) return;
    k->state = -1;
    k->why = why;
    HDS_INFO("[link] %s", why);
}

static void send_msg(HdsLink *k, int kind, u32 n)   // k->msg + 3 holds n bytes
{
    if (k->state < 0) return;
    put16(k->msg, n + 1);
    k->msg[2] = (u8)kind;
    if (k->io.write(k->io.user, k->msg, n + 3) < 0) { broken(k, "the connection broke"); return; }
    k->st.messages[0]++;
    k->lastSent = k->io.clock(k->io.user);
}

static void send_status(HdsLink *k)
{
    u8 *p = k->msg + 3;
    const LinkStatus *s = &k->me;
    put64(p, s->at + (u64)(k->translate ? k->off : 0));
    put32(p + 8, s->done);
    p[12] = (u8)(s->parked | s->over << 1 | s->joined << 2 | s->deciding << 3 | s->paused << 4);
    put32(p + 13, s->answersSent);
    put32(p + 17, s->answersRead);
    k->told = k->me;
    send_msg(k, M_STATUS, STATUS_LEN);
}

static int same(const LinkStatus *a, const LinkStatus *b)
{
    return a->at == b->at && a->done == b->done && a->parked == b->parked && a->over == b->over && a->joined == b->joined &&
           a->deciding == b->deciding && a->paused == b->paused && a->answersSent == b->answersSent && a->answersRead == b->answersRead;
}

// Its state, when it changed. Loose mode: the air time only when it moved by a few milliseconds, and at least twice a second.
static void publish(HdsLink *k)
{
    LinkStatus t;
    if (k->state < 0 || same(&k->me, &k->told)) return;
    if (!k->strict)
    {
        t = k->me;
        t.at = k->told.at;
        if (same(&t, &k->told) && (s64)(k->me.at - k->told.at) < REALIGN_US && (s64)(k->told.at - k->me.at) < REALIGN_US &&
            k->io.clock(k->io.user) - k->lastSent < 0.5) return;
    }
    send_status(k);
}

// A host waits for a client it has just accepted (its association answer is on its way, or just read)
static int answering(const HdsLink *k) { return k->me.answersSent > k->peer.answersRead || k->peer.deciding; }
// A client the other has accepted
static int answered(const HdsLink *k) { return k->peer.answersSent > k->me.answersRead || k->me.deciding; }

static int ready(HdsLink *k, int what, u64 now)
{
    switch (what)
    {
    case W_HOST_FRAME: return k->inCount || k->peer.over;
    case W_REPLY: return k->repCount || k->peer.over || (!k->peer.joined && !answering(k));
    case W_FRAME_END:
        return k->peer.over || k->me.joined || k->peer.joined || answering(k) || answered(k) || k->peer.done >= k->me.done;
    default:   // W_CLOCK: a client that follows this one can run by itself only up to what it was granted: that far is enough
    {
        u64 need = now - k->delay;
        if (k->peer.joined && (s64)(need - k->granted) > 0) need = k->granted;
        return k->peer.over || k->peer.parked || (s64)(k->peer.at - need) >= 0;
    }
    }
}

static void wait_for(HdsLink *k, int what, u64 now)
{
    double start = k->io.clock(k->io.user), t;
    publish(k);
    for (;;)
    {
        if (k->io.pump(k->io.user, 0) < 0) { broken(k, "the player left the link"); break; }
        if (k->state < 0 || (k->state > 0 && ready(k, what, now))) break;
        t = k->io.clock(k->io.user);
        if (k->strict && t - start > 20)
        {
            HDS_WARN("[link] stuck: air %llu, waits for %s", (unsigned long long)k->me.at,
                     what == W_HOST_FRAME ? "the host's next frame" : what == W_REPLY ? "a reply" : what == W_FRAME_END ? "a frame's end" : "the other's clock");
            broken(k, "stuck");
            break;
        }
        if (!k->strict && t - k->lastNews > k->timeout) { broken(k, "no news from the other console"); break; }
        if (!k->strict && t - k->lastSent >= 0.5) send_status(k);
        if (k->io.pump(k->io.user, k->strict ? 100 : 50) < 0) { broken(k, "the player left the link"); break; }
    }
    t = k->io.clock(k->io.user) - start;
    k->st.waited += t;
    if (t > k->st.worstWait) k->st.worstWait = t;
    if (t > 1.0 / 60) k->st.stalls++;
}

static int is_accept(const HdsAirFrame *f)   // an association answer that accepts
{
    return f->type == HDS_AIR_DATA && f->len >= 30 && f->data[0] == 0x10 && !f->data[26] && (f->data[28] & 15);
}

static void link_air_send(void *user, const HdsAirFrame *f)
{
    HdsLink *k = (HdsLink *)user;
    u8 *p = k->msg + 3;
    if (k->io.sent) k->io.sent(k->io.user, f);
    if (f->type == HDS_AIR_LINK) { k->me.joined = 1; k->me.deciding = 0; }
    if (f->type == HDS_AIR_UNLINK) k->me.joined = 0;
    if (f->type == HDS_AIR_TICK) k->granted = f->time + f->ahead;
    else if (f->type == HDS_AIR_ACK) k->granted = f->time + 128 + f->ahead;
    else if (f->type != HDS_AIR_REPLY && f->type != HDS_AIR_LINK && f->len) k->granted = f->time + 4u * f->len;
    if (is_accept(f)) k->me.answersSent++;
    if (k->state >= 0)   // (our hello went first: the other reads it before this)
    {
        p[0] = f->type; p[1] = f->channel; p[2] = f->rate2; p[3] = f->aid;
        put16(p + 4, f->len);
        put64(p + 6, f->time + (u64)(k->translate ? k->off : 0));
        put32(p + 14, f->ahead);
        memcpy(p + FRAME_HEAD, f->data, f->len);
        send_msg(k, f->type == HDS_AIR_REPLY ? M_REPLY : M_FRAME, FRAME_HEAD + f->len);
    }
    publish(k);
}

static int pop_in(HdsLink *k, HdsAirFrame *f)
{
    if (!k->inCount) return 0;
    *f = k->in[k->inHead];
    k->inHead = (k->inHead + 1) % QN;
    k->inCount--;
    if (k->io.taken) k->io.taken(k->io.user, f);
    return 1;
}

static int link_air_recv(void *user, u64 now, int wait, HdsAirFrame *f)
{
    HdsLink *k = (HdsLink *)user;
    k->me.at = now;
    k->me.deciding = 0;   // (it did not join)
    if (wait)
    {
        wait_for(k, W_HOST_FRAME, now);
        if (!k->inCount || k->state < 0) return -1;
        pop_in(k, f);
        return 1;
    }
    if (k->strict) wait_for(k, W_CLOCK, now);
    else
    {
        if (k->io.pump(k->io.user, 0) < 0) broken(k, "the player left the link");
        publish(k);
    }
    while (k->inCount)
    {
        const HdsAirFrame *q = &k->in[k->inHead];
        if ((s64)(now - q->time) < (s64)k->delay) return 0;
        pop_in(k, f);
        if (is_accept(f))
        {
            k->me.answersRead++;   // (as counted by the host when it sent it)
            k->me.deciding = 1;
        }
        if (f->type == HDS_AIR_LINK || f->type == HDS_AIR_UNLINK || (s64)(now - f->time) <= (s64)(k->delay + HOLD_US)) return 1;
    }
    return 0;
}

static u16 link_air_replies(void *user, u64 time, u16 mask, HdsAirFrame *out)
{
    HdsLink *k = (HdsLink *)user;
    k->me.at = time;
    for (;;)
    {
        HdsAirFrame *q;
        wait_for(k, W_REPLY, time);
        if (!k->repCount || k->state < 0) return 0;
        q = &k->rep[k->repHead];
        k->repHead = (k->repHead + 1) % RN;
        k->repCount--;
        if ((s64)(q->time - time) < 0 || !(mask & (1 << q->aid))) continue;   // an older CMD's
        if (!q->len) return 0;
        out[q->aid] = *q;
        return (u16)(1 << q->aid);
    }
}

HdsLink *hds_link_create(const HdsLinkIo *io, int strict, u64 delay, const HdsLinkHello *me)
{
    HdsLink *k = (HdsLink *)calloc(1, sizeof(HdsLink));
    u8 *p;
    if (!k) return 0;
    k->in = (HdsAirFrame *)malloc(sizeof(HdsAirFrame) * QN);
    k->rep = (HdsAirFrame *)malloc(sizeof(HdsAirFrame) * RN);
    if (!k->in || !k->rep) { hds_link_destroy(k); return 0; }
    k->io = *io;
    k->air.user = k;
    k->air.send = link_air_send;
    k->air.recv = link_air_recv;
    k->air.replies = link_air_replies;
    k->strict = strict;
    k->delay = delay;
    k->me_hello = *me;
    k->me_hello.name[sizeof(k->me_hello.name) - 1] = 0;
    k->me_hello.game[sizeof(k->me_hello.game) - 1] = 0;
    k->timeout = 6;
    k->lastNews = k->lastSent = io->clock(io->user);
    p = k->msg + 3;
    memcpy(p, "HDSL", 4);
    put16(p + 4, HDS_LINK_VERSION);
    p[6] = (u8)(strict != 0);
    memcpy(p + 7, k->me_hello.mac, 6);
    memcpy(p + 13, k->me_hello.name, 24);
    memcpy(p + 37, k->me_hello.game, 16);
    put64(p + 53, 0);   // (the air time comes with the statuses)
    send_msg(k, M_HELLO, HELLO_LEN);
    return k;
}

void hds_link_destroy(HdsLink *k)
{
    if (!k) return;
    if (k->state >= 0 && k->io.write)
    {
        k->msg[3] = 0;
        send_msg(k, M_BYE, 1);
    }
    free(k->in);
    free(k->rep);
    free(k);
}

const HdsAir *hds_link_air(HdsLink *k) { return &k->air; }
int hds_link_state(const HdsLink *k, const char **why)
{
    if (why) *why = k->why ? k->why : "";
    return k->state;
}
const HdsLinkHello *hds_link_peer(const HdsLink *k) { return &k->peer_hello; }

static void on_status(HdsLink *k, const u8 *p)
{
    LinkStatus *s = &k->peer;
    u64 at = get64(p);
    s->done = get32(p + 8);
    s->parked = p[12] & 1;
    s->over = p[12] >> 1 & 1;
    s->joined = p[12] >> 2 & 1;
    s->deciding = p[12] >> 3 & 1;
    s->paused = p[12] >> 4 & 1;
    s->answersSent = get32(p + 13);
    s->answersRead = get32(p + 17);
    if (k->translate)
    {
        // while they have not joined, keep the other's air time near this console's (one of them may have paused)
        s64 want = (s64)(at - k->me.at);
        if (!k->me.joined && !s->joined && !answering(k) && !answered(k) && (want - k->off > REALIGN_US || k->off - want > REALIGN_US))
            k->off = want;
        at -= (u64)k->off;
    }
    s->at = at;
}

static int on_message(HdsLink *k, const u8 *p, u32 n)   // p[0] = kind, n bytes
{
    int kind = p[0];
    p++;
    n--;
    if (k->state == 0 && kind != M_HELLO) return -1;
    switch (kind)
    {
    case M_HELLO:
        if (k->state != 0 || n != HELLO_LEN || memcmp(p, "HDSL", 4)) return -1;
        if (get16(p + 4) != HDS_LINK_VERSION) { broken(k, "the other console runs another version of the link"); return 0; }
        if (p[6] != (u8)(k->strict != 0)) { broken(k, "the other console runs in another mode"); return 0; }
        memcpy(k->peer_hello.mac, p + 7, 6);
        memcpy(k->peer_hello.name, p + 13, 24);
        memcpy(k->peer_hello.game, p + 37, 16);
        k->peer_hello.name[23] = 0;
        k->peer_hello.game[15] = 0;
        k->translate = !k->strict && memcmp(k->me_hello.mac, k->peer_hello.mac, 6) > 0;
        k->state = 1;
        HDS_INFO("[link] linked to \"%s\" (%s)", k->peer_hello.name, k->peer_hello.game);
        send_status(k);
        return 0;
    case M_STATUS:
        if (n != STATUS_LEN) return -1;
        on_status(k, p);
        return 0;
    case M_FRAME:
    case M_REPLY:
    {
        HdsAirFrame *f;
        u32 len;
        if (n < FRAME_HEAD) return -1;
        len = get16(p + 4);
        if (len > HDS_AIR_MAX || n != FRAME_HEAD + len || p[0] > HDS_AIR_UNLINK || p[3] > 15) return -1;
        if (kind == M_FRAME)
        {
            if (k->inCount == QN) { k->inHead = (k->inHead + 1) % QN; k->inCount--; k->st.dropped++; }
            f = &k->in[(k->inHead + k->inCount++) % QN];
        }
        else
        {
            if (k->repCount == RN) { k->repHead = (k->repHead + 1) % RN; k->repCount--; k->st.dropped++; }
            f = &k->rep[(k->repHead + k->repCount++) % RN];
        }
        f->type = p[0]; f->channel = p[1]; f->rate2 = p[2]; f->aid = p[3];
        f->len = (u16)len;
        f->time = get64(p + 6) - (u64)(k->translate ? k->off : 0);
        f->ahead = get32(p + 14);
        memcpy(f->data, p + FRAME_HEAD, len);
        return 0;
    }
    case M_BYE:
        if (n != 1) return -1;
        k->peer.over = 1;
        broken(k, "the other console left");
        return 0;
    }
    return -1;
}

int hds_link_input(HdsLink *k, const u8 *p, u32 n)
{
    if (k->state < 0) return 0;
    k->lastNews = k->io.clock(k->io.user);
    while (n)
    {
        u32 need, take;
        if (k->got < 2) need = 2;
        else
        {
            u32 len = get16(k->buf);
            if (!len || len > 1 + HDS_LINK_MSG_MAX) { broken(k, "a malformed message"); return -1; }
            need = 2 + len;
        }
        take = need - k->got < n ? need - k->got : n;
        memcpy(k->buf + k->got, p, take);
        k->got += take;
        p += take;
        n -= take;
        if (k->got == need && need > 2)
        {
            k->got = 0;
            k->st.messages[1]++;
            if (on_message(k, k->buf + 2, need - 2) < 0) { broken(k, "a malformed message"); return -1; }
            if (k->state < 0) return 0;
        }
    }
    return 0;
}

void hds_link_frame_end(HdsLink *k, long done)
{
    k->me.done = (u32)done;
    if (!k->strict) return;   // (loose: consoles that have not joined run freely)
    k->me.parked = 1;
    wait_for(k, W_FRAME_END, k->me.at);
    k->me.parked = 0;
}

void hds_link_pause(HdsLink *k, int paused)
{
    k->me.paused = (u8)(paused != 0);
    k->me.parked = (u8)(paused != 0);
    if (k->state >= 0) send_status(k);
}

void hds_link_idle(HdsLink *k)
{
    if (k->state < 0) return;
    if (k->io.pump(k->io.user, 0) < 0) { broken(k, "the player left the link"); return; }
    if (k->io.clock(k->io.user) - k->lastSent >= 0.5) send_status(k);
    if (k->io.clock(k->io.user) - k->lastNews > k->timeout && !k->strict) broken(k, "no news from the other console");
}

void hds_link_finish(HdsLink *k)
{
    k->me.over = 1;
    if (k->state >= 0) send_status(k);
}

void hds_link_stats(const HdsLink *k, HdsLinkStats *s) { *s = k->st; }
void hds_link_set_timeout(HdsLink *k, double seconds) { k->timeout = seconds; }
