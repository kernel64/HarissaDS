// HarissaDS - other Xbox consoles on the local network as wireless partners (xb_lan.h).
#include <xtl.h>
#include <winsockx.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "xb_lan.h"
#include "xb_net.h"
#include "../../core/common/hds_hash.h"
#include "../../core/common/hds_log.h"

#define SO_MARKINSECURE 0x5801   // RGH homebrew: allow this socket outside Xbox Live
#define LAN_UDP 47470
#define LAN_TCP 47471
#define ANNOUNCE_LEN 56          // "HDSD", version, MAC, busy, name[24], game[16], (spare)
#define PEERS 8

struct LanPeer
{
    u8 mac[6];
    char name[24], game[16];
    IN_ADDR ip;
    DWORD seen;   // GetTickCount of the last announcement
    int busy;
};

static CRITICAL_SECTION s_cs;
static volatile LONG s_started;
static int s_netUp;
static u8 s_mac[6];
static char s_game[16], s_name[24];        // (s_cs) the game running, "" none
static LanPeer s_peers[PEERS];             // (s_cs)
static SOCKET s_ready = INVALID_SOCKET;    // (s_cs) a connected socket for the emulation thread
static volatile LONG s_busy;               // the emulation thread runs a link

// ---- the emulation thread's link over a connected socket
struct LanConn
{
    SOCKET s;
    HdsLink *k;
    LARGE_INTEGER freq;
    int waitedMs;   // waited for the other in this DS frame
};
static LanConn s_conn;
// cost of the network calls on the emulation thread, for the [perf] lines
static struct { u32 sends, polls, waits; s64 sendT, pollT, waitT, waitMax; } s_cost;
static s64 ticks(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static int c_write(void *user, const u8 *p, u32 n)
{
    LanConn *c = (LanConn *)user;
    s64 t0 = ticks();
    while (n)
    {
        int r = send(c->s, (const char *)p, (int)n, 0);
        if (r <= 0) return -1;
        p += r;
        n -= (u32)r;
    }
    s_cost.sends++;
    s_cost.sendT += ticks() - t0;
    return 0;
}
static double c_clock(void *user)
{
    LanConn *c = (LanConn *)user;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)c->freq.QuadPart;
}
static int c_pump_io(void *user, int ms)
{
    LanConn *c = (LanConn *)user;
    u8 buf[8192];
    for (;;)
    {
        fd_set rd;
        timeval tv;
        int r;
        tv.tv_sec = ms / 1000;
        tv.tv_usec = (ms % 1000) * 1000;
        FD_ZERO(&rd);
        FD_SET(c->s, &rd);
        r = select(0, &rd, 0, 0, &tv);
        if (r < 0) return -1;
        if (r == 0)
        {
            // after a second of waiting for the other console, BACK leaves the link
            XINPUT_STATE st;
            c->waitedMs += ms;
            if (ms && c->waitedMs > 1000 && XInputGetState(0, &st) == ERROR_SUCCESS && (st.Gamepad.wButtons & XINPUT_GAMEPAD_BACK)) return -1;
            return 0;
        }
        r = recv(c->s, (char *)buf, sizeof(buf), 0);
        if (r <= 0) return -1;
        hds_link_input(c->k, buf, (u32)r);
        ms = 0;
    }
}
static int c_pump(void *user, int ms)
{
    s64 t = ticks();
    int r = c_pump_io(user, ms);
    t = ticks() - t;
    if (ms)
    {
        s_cost.waits++;
        s_cost.waitT += t;
        if (t > s_cost.waitMax) s_cost.waitMax = t;
    }
    else
    {
        s_cost.polls++;
        s_cost.pollT += t;
    }
    return r;
}
int xb_lan_cost(char *text, u32 size, int frames)
{
    double ms = 1000.0 / (double)s_conn.freq.QuadPart / frames;
    if (!s_conn.k || !size) return 0;
    _snprintf(text, size - 1, "a frame: %.1f waits %.2f ms (worst %.1f ms), %.1f sends %.2f ms, %.1f polls %.2f ms", (double)s_cost.waits / frames,
              s_cost.waitT * ms, s_cost.waitMax * ms * frames, (double)s_cost.sends / frames, s_cost.sendT * ms, (double)s_cost.polls / frames,
              s_cost.pollT * ms);
    text[size - 1] = 0;
    memset(&s_cost, 0, sizeof(s_cost));
    return 1;
}

// ---- the worker
static SOCKET sock(int type, int proto)
{
    SOCKET s = socket(AF_INET, type, proto);
    BOOL one = TRUE;
    if (s != INVALID_SOCKET) setsockopt(s, SOL_SOCKET, SO_MARKINSECURE, (const char *)&one, sizeof(one));
    return s;
}
static void nonblocking(SOCKET s, int on)
{
    u_long v = (u_long)on;
    ioctlsocket(s, FIONBIO, &v);
}
static void hand_over(SOCKET s)   // (s_cs held) a connected socket for the emulation thread
{
    BOOL one = TRUE;
    nonblocking(s, 0);
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    s_ready = s;
}
static SOCKET connect_to(IN_ADDR ip)   // up to 1.5 s
{
    SOCKET s = sock(SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a;
    fd_set wr;
    timeval tv = { 1, 500000 };
    if (s == INVALID_SOCKET) return s;
    nonblocking(s, 1);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(LAN_TCP);
    a.sin_addr = ip;
    connect(s, (sockaddr *)&a, sizeof(a));
    FD_ZERO(&wr);
    FD_SET(s, &wr);
    if (select(0, 0, &wr, 0, &tv) != 1) { closesocket(s); return INVALID_SOCKET; }
    return s;
}

static DWORD WINAPI lan_thread(void *)
{
    SOCKET udp, lis;
    sockaddr_in a;
    BOOL one = TRUE;
    DWORD lastSay = 0;
    XNADDR xna;
    u8 h[8];
    u64 x;
    if (!NetStart(0)) { HDS_INFO("[lan] no network: wireless off"); return 0; }
    while (XNetGetTitleXnAddr(&xna) == XNET_GET_XNADDR_PENDING) Sleep(100);
    x = hds_fnv1a64(HDS_FNV_BASIS, xna.abEnet, 6);
    memcpy(h, &x, 8);
    s_mac[0] = 0x00; s_mac[1] = 0x09; s_mac[2] = 0xBF;
    s_mac[3] = h[0]; s_mac[4] = h[1]; s_mac[5] = h[2];
    s_netUp = 1;
    HDS_INFO("[lan] wireless address %02X:%02X:%02X:%02X:%02X:%02X", s_mac[0], s_mac[1], s_mac[2], s_mac[3], s_mac[4], s_mac[5]);
    udp = sock(SOCK_DGRAM, IPPROTO_UDP);
    lis = sock(SOCK_STREAM, IPPROTO_TCP);
    if (udp == INVALID_SOCKET || lis == INVALID_SOCKET) { HDS_INFO("[lan] no sockets"); return 0; }
    setsockopt(udp, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(LAN_UDP);
    if (bind(udp, (sockaddr *)&a, sizeof(a))) HDS_INFO("[lan] UDP port %d taken (%d)", LAN_UDP, WSAGetLastError());
    a.sin_port = htons(LAN_TCP);
    if (bind(lis, (sockaddr *)&a, sizeof(a)) || listen(lis, 1)) HDS_INFO("[lan] TCP port %d taken (%d)", LAN_TCP, WSAGetLastError());
    nonblocking(udp, 1);
    nonblocking(lis, 1);
    for (;;)
    {
        u8 m[ANNOUNCE_LEN];
        char game[16];
        int i, n, len;
        DWORD now = GetTickCount();
        sockaddr_in from;
        Sleep(100);
        EnterCriticalSection(&s_cs);
        memcpy(game, s_game, sizeof(game));
        if (game[0] && now - lastSay >= 1000)   // "I am here"
        {
            memset(m, 0, sizeof(m));
            memcpy(m, "HDSD", 4);
            m[4] = HDS_LINK_VERSION;
            memcpy(m + 5, s_mac, 6);
            m[11] = (u8)(s_busy != 0 || s_ready != INVALID_SOCKET);
            memcpy(m + 12, s_name, 24);
            memcpy(m + 36, s_game, 16);
            a.sin_addr.s_addr = INADDR_BROADCAST;
            a.sin_port = htons(LAN_UDP);
            sendto(udp, (const char *)m, sizeof(m), 0, (sockaddr *)&a, sizeof(a));
            lastSay = now;
        }
        for (;;)   // what the others say
        {
            len = sizeof(from);
            n = recvfrom(udp, (char *)m, sizeof(m), 0, (sockaddr *)&from, &len);
            if (n != ANNOUNCE_LEN || memcmp(m, "HDSD", 4)) { if (n < 0) break; continue; }
            if (m[4] != HDS_LINK_VERSION || !memcmp(m + 5, s_mac, 6)) continue;
            for (i = 0; i < PEERS && memcmp(s_peers[i].mac, m + 5, 6) && s_peers[i].seen; i++) {}
            if (i == PEERS) for (i = 0; i < PEERS - 1 && now - s_peers[i].seen < 5000; i++) {}
            memcpy(s_peers[i].mac, m + 5, 6);
            s_peers[i].busy = m[11];
            memcpy(s_peers[i].name, m + 12, 24);
            memcpy(s_peers[i].game, m + 36, 16);
            s_peers[i].name[23] = s_peers[i].game[15] = 0;
            s_peers[i].ip = from.sin_addr;
            s_peers[i].seen = now;
        }
        if (game[0] && !s_busy && s_ready == INVALID_SOCKET)
        {
            SOCKET c = accept(lis, 0, 0);   // another console (or a PC test) connects to this one
            if (c != INVALID_SOCKET) { hand_over(c); HDS_INFO("[lan] a console connected"); }
            else
                for (i = 0; i < PEERS; i++)   // this one connects to a free console with a higher address
                {
                    LanPeer p = s_peers[i];
                    if (!p.seen || now - p.seen > 3000 || p.busy || memcmp(p.mac, s_mac, 6) <= 0) continue;
                    LeaveCriticalSection(&s_cs);
                    c = connect_to(p.ip);
                    EnterCriticalSection(&s_cs);
                    if (c == INVALID_SOCKET) continue;
                    if (!s_game[0] || s_busy) { closesocket(c); break; }
                    hand_over(c);
                    HDS_INFO("[lan] connected to \"%s\"", p.name);
                    break;
                }
        }
        LeaveCriticalSection(&s_cs);
    }
}

void xb_lan_start(void)
{
    HANDLE t;
    if (InterlockedExchange(&s_started, 1)) return;
    InitializeCriticalSection(&s_cs);
    QueryPerformanceFrequency(&s_conn.freq);
    s_conn.s = INVALID_SOCKET;
    t = CreateThread(0, 64 * 1024, lan_thread, 0, CREATE_SUSPENDED, 0);
    if (!t) return;
    XSetThreadProcessor(t, 1);
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
    ResumeThread(t);
    CloseHandle(t);
}

int xb_lan_mac(u8 *mac, int waitMs)
{
    int i;
    for (i = 0; !s_netUp && i < waitMs / 50; i++) Sleep(50);
    if (!s_netUp) return 0;
    memcpy(mac, s_mac, 6);
    return 1;
}

void xb_lan_game(const char *game, const char *name)
{
    if (!s_started) return;
    EnterCriticalSection(&s_cs);
    memset(s_game, 0, sizeof(s_game));
    memset(s_name, 0, sizeof(s_name));
    if (game) strncpy(s_game, game, sizeof(s_game) - 1);
    if (name) strncpy(s_name, name, sizeof(s_name) - 1);
    if (!game && s_ready != INVALID_SOCKET) { closesocket(s_ready); s_ready = INVALID_SOCKET; }
    LeaveCriticalSection(&s_cs);
}

HdsLink *xb_lan_take(void)
{
    SOCKET s;
    HdsLinkIo io;
    HdsLinkHello h;
    if (!s_started || s_busy) return 0;
    EnterCriticalSection(&s_cs);
    s = s_ready;
    s_ready = INVALID_SOCKET;
    if (s != INVALID_SOCKET) InterlockedExchange(&s_busy, 1);
    memset(&h, 0, sizeof(h));
    memcpy(h.mac, s_mac, 6);
    memcpy(h.name, s_name, sizeof(h.name) - 1);
    memcpy(h.game, s_game, sizeof(h.game) - 1);
    LeaveCriticalSection(&s_cs);
    if (s == INVALID_SOCKET) return 0;
    io.user = &s_conn;
    io.write = c_write;
    io.pump = c_pump;
    io.clock = c_clock;
    io.sent = 0;
    io.taken = 0;
    s_conn.s = s;
    s_conn.k = hds_link_create(&io, 0, 17000, &h);
    if (!s_conn.k) { closesocket(s); s_conn.s = INVALID_SOCKET; InterlockedExchange(&s_busy, 0); }
    return s_conn.k;
}

void xb_lan_frame(void) { s_conn.waitedMs = 0; }

void xb_lan_drop(HdsLink *k)
{
    if (!k || k != s_conn.k) return;
    hds_link_destroy(k);
    closesocket(s_conn.s);
    s_conn.s = INVALID_SOCKET;
    s_conn.k = 0;
    InterlockedExchange(&s_busy, 0);
}

int xb_lan_peers(char names[][24], int max)
{
    int i, n = 0;
    DWORD now = GetTickCount();
    if (!s_started) return 0;
    EnterCriticalSection(&s_cs);
    for (i = 0; i < PEERS && n < max; i++)
        if (s_peers[i].seen && now - s_peers[i].seen < 5000) memcpy(names[n++], s_peers[i].name, 24);
    LeaveCriticalSection(&s_cs);
    return n;
}
