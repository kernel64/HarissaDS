// HarissaDS - real microphone input on the Xbox 360 (xb_mic.h). APIs read in the XDK headers, samples
// (SoundLocationTracking, HeadsetAudio, AdvancedXMic) and help file; see docs/MIC_PLAN.md.
#include <xtl.h>
#include <xinput2.h>
#include <xaudio2.h>
#include <xhv2.h>
#include <xmic.h>
#include <NuiAudio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_blow.h"
#include "../../core/common/hds_log.h"
#include "../../core/common/hds_wav.h"
#include "xb_audio.h"
#include "xb_files.h"
#include "xb_mic.h"
#include "mic/xb_mic_module.h"

// ---------------------------------------------------------------------------
// Ring: capture thread -> main thread (one producer at a time: the backend in s_feed)

#define RING 16384u
static s16 s_ring[RING];
static volatile u32 s_wr, s_rd;
static volatile u32 s_blocks, s_samples, s_dropped;
static volatile int s_feed;   // XB_MIC_B_*: whose data goes into the ring

static void ring_push(const s16 *p, u32 n)
{
    u32 wr = s_wr, room = RING - (wr - s_rd), i;
    if (n > room)
    {
        s_dropped += n - room;
        n = room;
    }
    for (i = 0; i < n; i++) s_ring[(wr + i) & (RING - 1)] = p[i];
    MemoryBarrier();   // the samples before the index
    s_wr = wr + n;
    s_blocks++;
    s_samples += n;
}

static void ring_flush(void) { s_rd = s_wr; }

static double ms_now(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

static XbMicConfig s_cfg;
static int s_init, s_suspended, s_state, s_backend, s_port = -1, s_pollIn, s_talk;
static long s_hr;
static int s_logState = -1, s_logBackend = -1, s_logPort = -2;

// ---------------------------------------------------------------------------
// The module with the capture libraries (mic/xb_mic_module.h), loaded at the first use and kept

extern "C" const USHORT *XboxKrnlVersion;   // kernel export: major, minor, build, qfe
int xb_mic_dashboard(void) { return XboxKrnlVersion[2]; }

static const XbMicApi *s_api;
static int s_modTried, s_modState;
static long s_modErr;
static char s_modPath[128];   // ini micmodule=FILE (tests): this file instead of the embedded module

// `path` holds exactly these bytes (written if not). 0: yes.
static int module_file(const char *path, const void *data, u32 size)
{
    FILE *f = fopen(path, "rb");
    int same = 0;
    if (f)
    {
        u8 *b = (u8 *)malloc(size + 1);
        same = b && fread(b, 1, size + 1, f) == size && !memcmp(b, data, size);
        free(b);
        fclose(f);
    }
    if (same) return 0;
    f = fopen(path, "wb");
    if (!f) return -1;
    same = fwrite(data, 1, size, f) == size;
    if (fclose(f)) same = 0;
    if (!same) remove(path);
    return same ? 0 : -1;
}

// 1: s_api is there. Otherwise s_modState / s_modErr say why; tried once a run.
static int module_load(void)
{
    char sys[XB_PATH];
    const char *place[2] = { sys, "cache:\\harissads_mic.xex" };
    const char *path = s_modPath;
    double t0 = ms_now();
    HMODULE h;
    if (s_modTried) return s_api != 0;
    xb_files_system("harissads_mic.xex", sys, sizeof(sys));
    s_modTried = 1;
    if (!path[0])
    {
        void *data = 0;
        ULONG size = 0;
        if (!XGetModuleSection(GetModuleHandle(NULL), "hdsmic", &data, &size) || !data || !size)
        {
            s_modState = XB_MIC_ST_ERROR;
            s_modErr = (long)ERROR_NOT_FOUND;
            HDS_WARN("[mic] no microphone module in this build");
            return 0;
        }
        path = module_file(place[0], data, size) == 0 ? place[0] : module_file(place[1], data, size) == 0 ? place[1] : 0;
        if (!path)
        {
            s_modState = XB_MIC_ST_ERROR;
            s_modErr = (long)ERROR_WRITE_FAULT;
            HDS_WARN("[mic] cannot write %s (%lu bytes)", place[0], (unsigned long)size);
            return 0;
        }
    }
    h = LoadLibrary(path);
    if (h)
    {
        XbMicModuleApi get = (XbMicModuleApi)GetProcAddress(h, (LPCSTR)XB_MIC_MODULE_ORDINAL);
        const XbMicApi *a = get ? get() : 0;
        if (a && a->size == sizeof(*a) && a->version == XB_MIC_MODULE_VERSION) s_api = a;
        else s_modErr = (long)ERROR_BAD_FORMAT;
    }
    else
        s_modErr = (long)GetLastError();
    if (s_api)
        HDS_INFO("[mic] module %s loaded in %.1f ms", path, ms_now() - t0);
    else
    {
        s_modState = XB_MIC_ST_UNSUPPORTED;
        HDS_WARN("[mic] module %s refused by this system (dashboard %u, error %ld): no microphone", path,
                 (unsigned)xb_mic_dashboard(), s_modErr);
    }
    return s_api != 0;
}

void xb_mic_module_path(const char *path)
{
    _snprintf(s_modPath, sizeof(s_modPath) - 1, "%s", path ? path : "");
}

// ---------------------------------------------------------------------------
// Kinect: NuiAudio (its realtime thread calls nui_data with 256 samples every 16 ms)

static NUIAUDIO_HANDLE s_nui;
static int s_nuiOn, s_nuiRetry;
static DWORD s_nuiFlag;
static volatile LONG s_nuiErr;

static void nui_data(NUIAUDIO_RESULTS *r)
{
    if (s_feed == XB_MIC_B_NUI && r && r->pOutputMic) ring_push(r->pOutputMic, r->Duration);
    else if (r) s_blocks++;
}

static void nui_error(HRESULT hr) { s_nuiErr = hr ? hr : E_FAIL; }

// XB_MIC_ST_ABSENT / _WAIT / _READY from XNuiGetHardwareStatus (connected, then ready up to 7 s later)
static int nui_hw(DWORD *raw)
{
    DWORD s = s_api->nuiHardwareStatus();
    if (raw) *raw = s;
    if (!(s & XNUI_HARDWARE_STATUS_CONNECTED)) return XB_MIC_ST_ABSENT;
    if (s & XNUI_HARDWARE_STATUS_ERROR) return XB_MIC_ST_ERROR;
    return (s & XNUI_HARDWARE_STATUS_READY) ? XB_MIC_ST_READY : XB_MIC_ST_WAIT;
}

static HRESULT nui_start(void)
{
    UINT32 used = 0;
    HRESULT hr;
    s_nuiFlag = s_cfg.pipeline ? NUIAUDIO_SPEECH_PIPELINE : NUIAUDIO_CHAT_PIPELINE;
    s_nuiErr = 0;
    hr = s_api->nuiCreate((UINT32)s_cfg.cpu, nui_error, s_nuiFlag, s_nui, &used);
    if (FAILED(hr)) return hr;
    s_api->nuiRegister(s_nui, s_nuiFlag, nui_data);
    s_nuiOn = 1;
    HDS_INFO("[mic] NuiAudio %s pipeline started on hardware thread %u", s_cfg.pipeline ? "speech" : "chat", (unsigned)used);
    return S_OK;
}

static void nui_stop(void)
{
    if (!s_nuiOn) return;
    s_api->nuiUnregister(s_nui, nui_data);   // no call after it returns
    s_api->nuiRelease(s_nui);
    s_nuiOn = 0;
}

// ---------------------------------------------------------------------------
// Headset / Kinect shared mic: XHV2 (its worker calls xhv_raw per controller port, 16 kHz)

static IXHV2Engine *s_xhv;
static int s_xhvTalker[4], s_xhvHead[4], s_xhvShared[4], s_xhvRetry, s_xhvModeOn;
static volatile int s_xhvPort = -1;
static volatile u32 s_xhvBytes[4];
static HRESULT s_xhvTalkerHr[4];

static VOID xhv_raw(DWORD user, PVOID data, DWORD size, PBOOL voice)
{
    if (voice) *voice = FALSE;   // custom voice detection: no chat packets are built
    if (user < 4) s_xhvBytes[user] += size;
    if (s_feed == XB_MIC_B_XHV && (int)user == s_xhvPort && data) ring_push((const s16 *)data, size / 2);
}

static HRESULT xhv_start(void)
{
    XHV_PROCESSING_MODE mode = s_api->xhvVoiceChat;
    XHV_INIT_PARAMS p;
    HANDLE worker = 0;
    HRESULT hr;
    int i;
    memset(&p, 0, sizeof(p));
    p.dwMaxRemoteTalkers = 0;
    p.dwMaxLocalTalkers = XHV_MAX_LOCAL_TALKERS;
    if (s_cfg.xhvMode)
    {
        p.localTalkerEnabledModes = &mode;
        p.dwNumLocalTalkerEnabledModes = 1;
    }
    p.bCustomVADProvided = TRUE;
    p.bRelaxPrivileges = TRUE;
    p.pfnMicrophoneRawDataReady = xhv_raw;
    hr = s_api->xhvCreate(&p, &worker, &s_xhv);   // (on the module's own XAudio2 engine: xb_mic_module.h)
    if (FAILED(hr))
    {
        // (the help allows 0 remote talkers; one more try with 1 in case this system disagrees)
        HDS_INFO("[mic] XHV2CreateEngine with 0 remote talkers: %08lX, again with 1", (unsigned long)hr);
        p.dwMaxRemoteTalkers = 1;
        p.remoteTalkerEnabledModes = p.localTalkerEnabledModes;
        p.dwNumRemoteTalkerEnabledModes = p.dwNumLocalTalkerEnabledModes;
        worker = 0;
        hr = s_api->xhvCreate(&p, &worker, &s_xhv);
    }
    if (FAILED(hr))
    {
        s_xhv = 0;
        s_api->xhvRelease(0);
        return hr;
    }
    if (worker)
    {
        XSetThreadProcessor(worker, (DWORD)s_cfg.cpu);   // (default 1: our 2D worker's)
        CloseHandle(worker);
    }
    s_xhvModeOn = s_cfg.xhvMode;
    for (i = 0; i < 4; i++)
    {
        s_xhvTalkerHr[i] = s_xhv->RegisterLocalTalker((DWORD)i);
        s_xhvTalker[i] = SUCCEEDED(s_xhvTalkerHr[i]);
        s_xhvHead[i] = s_xhvShared[i] = 0;
        if (s_xhvTalker[i] && s_xhvModeOn)
        {
            HRESULT m = s_xhv->StartLocalProcessingModes((DWORD)i, &mode, 1);
            if (FAILED(m)) HDS_INFO("[mic] XHV2 port %d: StartLocalProcessingModes %08lX", i, (unsigned long)m);
        }
    }
    HDS_INFO("[mic] XHV2 engine created (local talkers: %08lX %08lX %08lX %08lX)", (unsigned long)s_xhvTalkerHr[0],
             (unsigned long)s_xhvTalkerHr[1], (unsigned long)s_xhvTalkerHr[2], (unsigned long)s_xhvTalkerHr[3]);
    return S_OK;
}

static void xhv_stop(void)
{
    int i;
    if (!s_xhv) return;
    XHV_PROCESSING_MODE mode = s_api->xhvVoiceChat;
    for (i = 0; i < 4; i++)
        if (s_xhvTalker[i])
        {
            if (s_xhvModeOn) s_xhv->StopLocalProcessingModes((DWORD)i, &mode, 1);
            s_xhv->UnregisterLocalTalker((DWORD)i);
            s_xhvTalker[i] = 0;
        }
    s_api->xhvRelease(s_xhv);
    s_xhv = 0;
    s_xhvPort = -1;
}

// A controller port reports a voice device (a headset plugged into a pad, a wireless headset)
static int xhv_voice_device(void)
{
    DWORD i;
    for (i = 0; i < 4; i++)
    {
        XINPUT_CAPABILITIES c;
        memset(&c, 0, sizeof(c));
        if (XInputGetCapabilities(i, 0, &c) == ERROR_SUCCESS && (c.Flags & XINPUT_CAPS_VOICE_SUPPORTED)) return 1;
    }
    return 0;
}

// ports with a headset (not the shared mic) / with the shared mic; chat packets drained (none expected)
static void xhv_poll(int *headPort, int *sharedPort)
{
    int i;
    *headPort = *sharedPort = -1;
    if (!s_xhv) return;
    for (i = 0; i < 4; i++)
    {
        s_xhvHead[i] = s_xhvTalker[i] ? s_xhv->IsHeadsetPresent((DWORD)i) != 0 : 0;
        s_xhvShared[i] = s_xhvTalker[i] ? s_xhv->IsSharedMicPresent((DWORD)i) != 0 : 0;
        if (s_xhvHead[i] && !s_xhvShared[i] && *headPort < 0) *headPort = i;
        if (s_xhvShared[i] && *sharedPort < 0) *sharedPort = i;
    }
    {
        DWORD flags = s_xhv->GetDataReadyFlags();
        for (i = 0; i < 4; i++)
            if (flags & (1u << (XHV_VOICECHAT_DATA_READY_OFFSET + i)))
            {
                BYTE buf[XHV_MAX_VOICECHAT_PACKETS * XHV_VOICECHAT_MODE_PACKET_SIZE];
                DWORD size = sizeof(buf), packets = 0;
                s_xhv->GetLocalChatData((DWORD)i, buf, &size, &packets);
            }
    }
}

static int xhv_any_talker(void)
{
    int i;
    for (i = 0; i < 4; i++)
        if (s_xhvTalker[i]) return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// USB / wireless microphone: XMic on a thread of ours (two 8 ms requests kept pending, completion polled)

#define XM_BUF 8192
struct XmReq
{
    XOVERLAPPED ov;
    WORD len[XMIC_FRAME_MAX];
    int pending;
};
static HANDLE s_xmThread;
static volatile int s_xmQuit, s_xmPort = -1, s_xmRate, s_xmWireless, s_xmStarted;
static volatile DWORD s_xmErr;
static volatile float s_xmGain = 1.0f;   // the gain set in the device: its noise is that much louder too
static volatile u32 s_xmStatus[4];
static u8 s_xmBuf[2][XM_BUF];
static XmReq s_xmReq[2];

// Low cut for these microphones: 2nd-order Butterworth high-pass, 150 Hz at 16 kHz (50 Hz: -19 dB, 60 Hz: -16 dB). At its
// highest gain a USB headset brings mains hum at -34 dBFS, 98 % of what it hears in a quiet room (measured): it held the
// noise gate open and covered soft breath. One producer at a time (the XMic thread).
static float s_hpX1, s_hpX2, s_hpY1, s_hpY2;
static void xm_low_cut(s16 *p, u32 n)
{
    const float b0 = 0.9592031f, a1 = -1.9167412f, a2 = 0.9200714f;
    u32 i;
    for (i = 0; i < n; i++)
    {
        float x = (float)p[i], y = b0 * (x - 2.0f * s_hpX1 + s_hpX2) - a1 * s_hpY1 - a2 * s_hpY2;
        s_hpX2 = s_hpX1;
        s_hpX1 = x;
        s_hpY2 = s_hpY1;
        s_hpY1 = y;
        p[i] = (s16)(y > 32767.0f ? 32767.0f : y < -32768.0f ? -32768.0f : y);
    }
}

static void xm_issue(int dev, int k, DWORD frames, DWORD frameLen)
{
    DWORD e;
    memset(&s_xmReq[k].ov, 0, sizeof(XOVERLAPPED));
    memset(s_xmReq[k].len, 0, sizeof(s_xmReq[k].len));
    e = s_api->micRequest((DWORD)dev, frames, s_xmBuf[k], s_xmReq[k].len, &s_xmReq[k].ov);
    s_xmReq[k].pending = e == ERROR_IO_PENDING || e == ERROR_SUCCESS;
    if (!s_xmReq[k].pending) s_xmErr = e;
    (void)frameLen;
}

static DWORD WINAPI xm_main(LPVOID)
{
    DWORD dev = 0, frames = 0, frameLen = 0, scanAt = 0;
    u32 acc = 0, accN = 0, decim = 3;
    s16 out[XM_BUF / 2];
    int k;
    while (!s_xmQuit)
    {
        if (s_xmPort < 0)
        {
            DWORD now = GetTickCount();
            if ((int)(now - scanAt) >= 0)
            {
                int i;
                scanAt = now + 250;
                for (i = 0; i < 4; i++)
                {
                    DWORD st = s_api->micStatus(XInput2MicDevice((DWORD)i));
                    s_xmStatus[i] = st;
                    if (st == XMICSTATUS_CONNECTED && s_xmPort < 0)
                    {
                        XMICCAPABILITIES caps;
                        DWORD flag, e;
                        dev = XInput2MicDevice((DWORD)i);
                        memset(&caps, 0, sizeof(caps));
                        e = s_api->micCapabilities(dev, &caps);
                        if (e != ERROR_SUCCESS) { s_xmErr = e; scanAt = now + 1000; continue; }
                        float gain = 0;
                        s_xmWireless = (caps.dwFeatures & XMICFEATURE_WIRELESS) != 0;
                        flag = (caps.dwSampleRatesSupported & XMICSAMPLERATE_32000) ? XMICSAMPLERATE_32000 : XMICSAMPLERATE_48000;
                        s_xmRate = flag == XMICSAMPLERATE_32000 ? 32000 : 48000;
                        decim = (u32)s_xmRate / XB_MIC_RATE;
                        frameLen = 0;
                        e = s_api->micStart(dev, flag, &frameLen, NULL);   // blocks until started (this thread)
                        if (e != ERROR_SUCCESS || !frameLen) { s_xmErr = e ? e : (DWORD)E_FAIL; scanAt = now + 1000; continue; }
                        frames = s_xmWireless ? 1 : 8;               // 8 ms a request either way
                        while (frames > 1 && frames * frameLen > XM_BUF) frames--;
                        if (frames * frameLen > XM_BUF) { s_api->micStop(dev, NULL); s_xmErr = (DWORD)E_OUTOFMEMORY; scanAt = now + 5000; continue; }
                        // its own gain is low (a USB headset in HarissaDC: a close voice peaks at ~1000 of 32767): the highest
                        if (s_api->micGetGain(dev, XMICGAIN_MAX, &gain) == ERROR_SUCCESS) s_api->micSetGain(dev, gain, NULL);
                        s_xmGain = gain > 1.0f ? (gain < 8.0f ? gain : 8.0f) : 1.0f;
                        HDS_INFO("[mic] XMic port %d: %04X:%04X, %d Hz, gain %d %%%s", i, caps.wVendorId, caps.wProductId, s_xmRate,
                                 (int)(gain * 100.0f), s_xmWireless ? ", wireless" : "");
                        acc = accN = 0;
                        s_hpX1 = s_hpX2 = s_hpY1 = s_hpY2 = 0;
                        s_xmPort = i;
                        s_xmStarted = 1;
                        xm_issue((int)dev, 0, frames, frameLen);
                        xm_issue((int)dev, 1, frames, frameLen);
                    }
                }
            }
        }
        else
        {
            DWORD st = s_api->micStatus(dev);
            s_xmStatus[s_xmPort] = st;
            for (k = 0; k < 2; k++)
                if (s_xmReq[k].pending && XHasOverlappedIoCompleted(&s_xmReq[k].ov))
                {
                    u32 f, n = 0;
                    s_xmReq[k].pending = 0;
                    for (f = 0; f < frames; f++)
                    {
                        const s16 *p = (const s16 *)(s_xmBuf[k] + f * frameLen);
                        u32 i, cnt = s_xmReq[k].len[f] / 2;
                        for (i = 0; i < cnt; i++)
                        {
                            // decimation by 3 (48 kHz) or 2 (32 kHz): the average of each group
                            acc += (u32)(s32)p[i];
                            if (++accN == decim)
                            {
                                out[n++] = (s16)((s32)acc / (s32)decim);
                                acc = accN = 0;
                            }
                        }
                    }
                    xm_low_cut(out, n);
                    if (n && s_feed == XB_MIC_B_XMIC) ring_push(out, n);
                    else s_blocks++;
                    if (st == XMICSTATUS_STARTED && !s_xmQuit) xm_issue((int)dev, k, frames, frameLen);
                }
            if (!s_xmReq[0].pending && !s_xmReq[1].pending)
            {
                // unplugged, or both requests refused: scan again
                HDS_INFO("[mic] XMic port %d: capture ended (status %lu, error %lu)", s_xmPort, st, s_xmErr);
                if (st == XMICSTATUS_STARTED) s_api->micStop(dev, NULL);
                s_xmPort = -1;
                s_xmStarted = 0;
                scanAt = GetTickCount() + 1000;
            }
        }
        Sleep(2);
    }
    if (s_xmPort >= 0)
    {
        DWORD t0 = GetTickCount();
        s_api->micStop(dev, NULL);
        while ((s_xmReq[0].pending && !XHasOverlappedIoCompleted(&s_xmReq[0].ov)) ||
               (s_xmReq[1].pending && !XHasOverlappedIoCompleted(&s_xmReq[1].ov)))
        {
            if (GetTickCount() - t0 > 500) break;
            Sleep(2);
        }
        s_xmReq[0].pending = s_xmReq[1].pending = 0;
        s_xmPort = -1;
        s_xmStarted = 0;
    }
    return 0;
}

static int xm_start(void)
{
    if (s_xmThread) return 0;
    s_xmQuit = 0;
    s_xmPort = -1;
    s_xmStarted = 0;
    s_xmThread = CreateThread(NULL, 64 * 1024, xm_main, NULL, CREATE_SUSPENDED, NULL);
    if (!s_xmThread) return -1;
    XSetThreadProcessor(s_xmThread, (DWORD)s_cfg.cpu);
    ResumeThread(s_xmThread);
    return 0;
}

static void xm_stop(void)
{
    if (!s_xmThread) return;
    s_xmQuit = 1;
    if (WaitForSingleObject(s_xmThread, 2000) != WAIT_OBJECT_0) HDS_WARN("[mic] XMic thread did not stop in 2 s");
    CloseHandle(s_xmThread);
    s_xmThread = 0;
}

// ---------------------------------------------------------------------------
// Selection (main thread)

static void stop_all(void)
{
    s_feed = XB_MIC_B_NONE;
    nui_stop();
    xhv_stop();
    xm_stop();
    ring_flush();
    s_backend = XB_MIC_B_NONE;
    s_port = -1;
}

static void poll(void)
{
    int want = s_cfg.source, choice = XB_MIC_B_NONE, state = XB_MIC_ST_ABSENT, port = -1;
    int needXhv, needXm, head = -1, shared = -1, kin;
    DWORD raw = 0;
    if (s_suspended || want == XB_MIC_OFF)
    {
        if (s_backend != XB_MIC_B_NONE || s_nuiOn || s_xhv || s_xmThread) stop_all();
        s_state = XB_MIC_ST_OFF;
        return;
    }
    if (!module_load())
    {
        s_state = s_modState;
        s_hr = s_modErr;
        return;
    }
    needXhv = want == XB_MIC_HEADSET || want == XB_MIC_AUTO || (want == XB_MIC_KINECT && s_cfg.xhvKinect);
    // XHV2 (and the XAudio2 engine it runs on) only while a headset is there; the Kinect test path has no such sign
    if (needXhv && !s_cfg.xhvKinect && !xhv_voice_device()) needXhv = 0;
    needXm = want == XB_MIC_USB || want == XB_MIC_AUTO;
    if (needXhv && !s_xhv)
    {
        if (s_xhvRetry > 0) s_xhvRetry--;
        else
        {
            HRESULT hr = xhv_start();
            if (FAILED(hr))
            {
                s_hr = hr;
                s_xhvRetry = 10;   // polls (1 Hz)
                HDS_WARN("[mic] XHV2CreateEngine failed: %08lX", (unsigned long)hr);
            }
        }
    }
    else if (!needXhv && s_xhv)
        xhv_stop();
    if (needXm && !s_xmThread && xm_start()) HDS_WARN("[mic] cannot start the XMic thread");
    else if (!needXm && s_xmThread)
        xm_stop();
    xhv_poll(&head, &shared);
    kin = nui_hw(&raw);

    // automatic: a headset, else a USB microphone, else the Kinect (as HarissaDC)
    if ((want == XB_MIC_HEADSET || want == XB_MIC_AUTO) && head >= 0)
    {
        choice = XB_MIC_B_XHV;
        port = head;
    }
    else if ((want == XB_MIC_USB || want == XB_MIC_AUTO) && s_xmStarted && s_xmPort >= 0)
    {
        choice = XB_MIC_B_XMIC;
        port = s_xmPort;
    }
    else if (want == XB_MIC_KINECT || want == XB_MIC_AUTO)
    {
        if (!s_cfg.xhvKinect && (kin == XB_MIC_ST_READY || s_nuiOn)) choice = XB_MIC_B_NUI;
        else if (shared >= 0) { choice = XB_MIC_B_XHV; port = shared; }
        else if (kin == XB_MIC_ST_WAIT) state = XB_MIC_ST_WAIT;
        else if (kin == XB_MIC_ST_ERROR)
        {
            // plugged, but the console reports a fault (seen on a real one: it cleared by itself after 95 s)
            state = XB_MIC_ST_ERROR;
            s_hr = (long)raw;
        }
    }
    if (choice == XB_MIC_B_NONE && want == XB_MIC_HEADSET && s_xhv && !xhv_any_talker()) state = XB_MIC_ST_PROFILE;
    if (choice == XB_MIC_B_NONE && needXhv && !s_xhv && s_hr) state = XB_MIC_ST_ERROR;

    // NuiAudio lifetime: only while it is the one capturing
    if (s_nuiOn && s_nuiErr)
    {
        HDS_WARN("[mic] NuiAudio error %08lX (Kinect unplugged?): released", (unsigned long)s_nuiErr);
        s_hr = s_nuiErr;
        if (s_feed == XB_MIC_B_NUI) s_feed = XB_MIC_B_NONE;
        nui_stop();
        s_nuiRetry = 2;
        if (choice == XB_MIC_B_NUI) choice = XB_MIC_B_NONE;
    }
    if (choice == XB_MIC_B_NUI && !s_nuiOn)
    {
        if (s_nuiRetry > 0)
        {
            s_nuiRetry--;
            choice = XB_MIC_B_NONE;
            state = XB_MIC_ST_WAIT;
        }
        else
        {
            HRESULT hr = nui_start();
            if (FAILED(hr))
            {
                HDS_WARN("[mic] NuiAudioCreate failed: %08lX", (unsigned long)hr);
                s_hr = hr;
                s_nuiRetry = 5;
                choice = XB_MIC_B_NONE;
                state = XB_MIC_ST_ERROR;
            }
        }
    }
    if (choice != XB_MIC_B_NUI && s_nuiOn)
    {
        if (s_feed == XB_MIC_B_NUI) s_feed = XB_MIC_B_NONE;
        nui_stop();
    }
    if (choice == XB_MIC_B_XHV) s_xhvPort = port;
    if (choice != s_feed)
    {
        s_feed = choice;
        ring_flush();
    }
    s_backend = choice;
    s_port = port;
    if (choice != XB_MIC_B_NONE) state = XB_MIC_ST_READY;
    s_state = state;
    if (s_state != s_logState || s_backend != s_logBackend || s_port != s_logPort)
    {
        HDS_INFO("[mic] source %s: backend %s, port %d, state %s (Kinect status %s, XHV2 %s, XMic thread %s)",
                 xb_mic_source_name(want), xb_mic_backend_name(s_backend), s_port, xb_mic_state_name(s_state),
                 xb_mic_state_name(kin), s_xhv ? "on" : "off", s_xmThread ? "on" : "off");
        s_logState = s_state;
        s_logBackend = s_backend;
        s_logPort = s_port;
    }
}

// ---------------------------------------------------------------------------
// Processing (main thread)

static float s_gain = 1.0f, s_dcX, s_dcY, s_env, s_gateG = 1.0f, s_talkG = 1.0f;
static int s_gateOpen = 1, s_gateHold, s_peak, s_peakDecay;
static u32 s_clipped;
static HdsBlow s_blow;
static u32 s_blows;
static s16 *s_rec;
static u32 s_recLen, s_recMax;

static const float s_gateThr[4] = { 0.0f, 100.0f, 300.0f, 1000.0f };   // envelope, 16-bit units (-50 / -41 / -30 dBFS)

void xb_mic_config_default(XbMicConfig *c)
{
    memset(c, 0, sizeof(*c));
    c->source = XB_MIC_OFF;
    c->gainDb = 0;
    c->gate = 1;
    c->talk = 0;
    c->blow = 1;
    c->pipeline = 0;
    c->cpu = 5;
    c->xhvKinect = 0;
    c->xhvMode = 1;
}

int xb_mic_init(void)
{
    if (s_init) return 0;
    xb_mic_config_default(&s_cfg);
    s_init = 1;
    s_state = XB_MIC_ST_OFF;
    return 0;
}

void xb_mic_configure(const XbMicConfig *c)
{
    XbMicConfig n = *c;
    int restart;
    if (!s_init) xb_mic_init();
    if (n.source < 0 || n.source >= XB_MIC_SOURCES) n.source = XB_MIC_OFF;
    if (n.gainDb < -12) n.gainDb = -12;
    if (n.gainDb > 36) n.gainDb = 36;
    if (n.gate < 0 || n.gate > 3) n.gate = 1;
    if (n.cpu < 0 || n.cpu > 5) n.cpu = 5;
    restart = n.source != s_cfg.source || n.pipeline != s_cfg.pipeline || n.xhvKinect != s_cfg.xhvKinect ||
              n.xhvMode != s_cfg.xhvMode || n.cpu != s_cfg.cpu;
    s_cfg = n;
    s_gain = powf(10.0f, (float)n.gainDb / 20.0f);
    if (restart)
    {
        stop_all();
        s_hr = 0;
        s_nuiRetry = s_xhvRetry = 0;
        s_pollIn = 0;   // at the next frame
        s_logState = -1;
    }
}

void xb_mic_frame(int talkHeld)
{
    if (!s_init) return;
    s_talk = talkHeld;
    if (--s_pollIn <= 0)
    {
        s_pollIn = 60;
        poll();
    }
}

u32 xb_mic_read(s16 *out, u32 max)
{
    u32 wr = s_wr, rd = s_rd, n, i;
    // room noise grows with the gain set in a USB microphone (measured, 463 %: -51 dBFS, taken for a blow at the
    // Kinect's threshold), so what counts as sound does too
    float scale = s_backend == XB_MIC_B_XMIC ? s_xmGain : 1.0f;
    float thr = s_gateThr[s_cfg.gate & 3] * scale;
    float talkT = (!s_cfg.talk || s_talk) ? 1.0f : 0.0f;
    s_blow.scale = scale;
    MemoryBarrier();   // the index before the samples
    n = wr - rd;
    if (n > RING) n = RING;
    if (n > max)
    {
        rd = wr - max;
        n = max;
    }
    for (i = 0; i < n; i++)
    {
        float x = (float)s_ring[(rd + i) & (RING - 1)], y, a, gateT;
        s32 o;
        // DC blocker (one-pole high-pass, ~60 Hz at 16 kHz), gain
        y = x - s_dcX + 0.9767f * s_dcY;
        s_dcX = x;
        s_dcY = y;
        if (s_cfg.blow)
        {
            int was = s_blow.on;
            hds_blow_push(&s_blow, y);   // the sound before the gain: a raised gain must not turn room noise into a blow
            if (s_blow.on && !was) s_blows++;
        }
        y *= s_gain;
        // noise gate: envelope follower, hysteresis (closes at half the threshold), 150 ms hold
        a = y < 0 ? -y : y;
        s_env = a > s_env ? a : s_env * 0.9990f;
        if (thr <= 0.0f || s_env >= thr)
        {
            s_gateOpen = 1;
            s_gateHold = XB_MIC_RATE * 150 / 1000;
        }
        else if (s_env < thr * 0.5f)
        {
            if (s_gateHold > 0) s_gateHold--;
            else s_gateOpen = 0;
        }
        // gate and talk control fade over 8 ms (a hard cut is a click, and a click reads as a blow)
        gateT = s_gateOpen ? 1.0f : 0.0f;
        if (s_gateG < gateT) { s_gateG += 1.0f / 128.0f; if (s_gateG > gateT) s_gateG = gateT; }
        else if (s_gateG > gateT) { s_gateG -= 1.0f / 128.0f; if (s_gateG < gateT) s_gateG = gateT; }
        if (s_talkG < talkT) { s_talkG += 1.0f / 128.0f; if (s_talkG > talkT) s_talkG = talkT; }
        else if (s_talkG > talkT) { s_talkG -= 1.0f / 128.0f; if (s_talkG < talkT) s_talkG = talkT; }
        o = (s32)(y * s_gateG * s_talkG);
        if (o > 32767) { o = 32767; s_clipped++; }
        if (o < -32768) { o = -32768; s_clipped++; }
        out[i] = (s16)o;
        if (o < 0) o = -o;
        if (o > s_peak) { s_peak = o; s_peakDecay = 0; }
    }
    s_rd = rd + n;
    // level meter: holds 0.25 s, then falls
    if (++s_peakDecay > 15) s_peak = s_peak * 7 / 8;
    if (s_rec && n)
    {
        u32 k = n < s_recMax - s_recLen ? n : s_recMax - s_recLen;
        memcpy(s_rec + s_recLen, out, k * sizeof(s16));
        s_recLen += k;
        if (s_recLen >= s_recMax) xb_mic_record_stop();
    }
    return n;
}

int xb_mic_blowing(void) { return s_cfg.blow && s_blow.on && (!s_cfg.talk || s_talk); }

void xb_mic_flush(void)
{
    ring_flush();
    hds_blow_reset(&s_blow);
    if (++s_peakDecay > 15) s_peak = s_peak * 7 / 8;
}

void xb_mic_status(XbMicStatus *out)
{
    memset(out, 0, sizeof(*out));
    out->source = s_cfg.source;
    out->backend = s_backend;
    out->state = s_state;
    out->port = s_port;
    out->peak = s_peak;
    out->hr = s_hr;
    out->blocks = s_blocks;
    out->samples = s_samples;
    out->dropped = s_dropped;
    out->clipped = s_clipped;
    out->blows = s_blows;
}

void xb_mic_suspend(void)
{
    if (!s_init) return;
    s_suspended = 1;
    stop_all();
    s_state = XB_MIC_ST_OFF;
}

void xb_mic_resume(void)
{
    if (!s_init) return;
    s_suspended = 0;
    s_pollIn = 0;
    s_logState = -1;
}

void xb_mic_shutdown(void)
{
    if (!s_init) return;
    xb_mic_record_stop();
    xb_mic_suspend();
}

static const char *const s_srcName[XB_MIC_SOURCES] = { "off", "kinect", "headset", "usb", "auto" };
static const char *const s_bkName[XB_MIC_BACKENDS] = { "none", "NuiAudio", "XHV2", "XMic" };
static const char *const s_stName[7] = { "off", "not connected", "starting", "ready", "error", "no profile", "not supported by this system" };

const char *xb_mic_source_name(int s) { return s >= 0 && s < XB_MIC_SOURCES ? s_srcName[s] : "?"; }
const char *xb_mic_backend_name(int b) { return b >= 0 && b < XB_MIC_BACKENDS ? s_bkName[b] : "?"; }
const char *xb_mic_state_name(int s) { return s >= 0 && s < 7 ? s_stName[s] : "?"; }

int xb_mic_source_from_name(const char *s)
{
    int i;
    if (!s || !*s) return -1;
    if (s[0] >= '0' && s[0] <= '9') return (int)strtol(s, 0, 0) < XB_MIC_SOURCES ? (int)strtol(s, 0, 0) : -1;
    if (!_stricmp(s, "none") || !_stricmp(s, "button")) return XB_MIC_OFF;
    for (i = 0; i < XB_MIC_SOURCES; i++)
        if (!_stricmp(s, s_srcName[i])) return i;
    return -1;
}

// ---------------------------------------------------------------------------
// Diagnostics

void xb_mic_record_start(int seconds)
{
    xb_mic_record_stop();
    if (seconds <= 0) return;
    s_recMax = (u32)seconds * XB_MIC_RATE;
    s_recLen = 0;
    s_rec = (s16 *)malloc(s_recMax * sizeof(s16));
    if (!s_rec) s_recMax = 0;
    else HDS_INFO("[mic] recording %d s of the processed stream to game:\\logs\\mic_capture.wav", seconds);
}

void xb_mic_record_stop(void)
{
    if (!s_rec) return;
    if (hds_wav_write_mono16("game:\\logs\\mic_capture.wav", s_rec, s_recLen, XB_MIC_RATE) == 0)
        HDS_INFO("[mic] game:\\logs\\mic_capture.wav: %u samples (%.1f s)", s_recLen, s_recLen / (double)XB_MIC_RATE);
    else
        HDS_WARN("[mic] cannot write game:\\logs\\mic_capture.wav");
    free(s_rec);
    s_rec = 0;
    s_recLen = s_recMax = 0;
}

// one capture of up to `seconds`, raw (no processing): level, callbacks, WAV
static void test_capture(const char *name, int backend, int seconds, int xhvPortKind)
{
    u32 max = (u32)seconds * XB_MIC_RATE, len = 0, b0 = s_blocks, s0 = s_samples, d0 = s_dropped, xb0[4];
    s16 *buf = (s16 *)malloc((max ? max : 1) * sizeof(s16));
    double t0 = ms_now(), firstAt = -1;
    double sum2 = 0;
    u32 got = 0;
    int peak = 0, i;
    char path[64];
    for (i = 0; i < 4; i++) xb0[i] = s_xhvBytes[i];
    if (!buf) return;
    ring_flush();
    s_feed = backend;
    while (ms_now() - t0 < seconds * 1000.0)
    {
        u32 wr, n, k;
        Sleep(16);
        if (backend == XB_MIC_B_XHV)
        {
            int head, shared;
            xhv_poll(&head, &shared);
            s_xhvPort = xhvPortKind ? shared : head;
        }
        wr = s_wr;
        MemoryBarrier();
        n = wr - s_rd;
        if (n > RING) n = RING;
        if (n && firstAt < 0) firstAt = ms_now() - t0;
        for (k = 0; k < n; k++)
        {
            s16 v = s_ring[(s_rd + k) & (RING - 1)];
            int a = v < 0 ? -v : v;
            if (len < max) buf[len++] = v;
            if (a > peak) peak = a;
            sum2 += (double)v * v;
            got++;
        }
        s_rd = s_rd + n;
    }
    s_feed = XB_MIC_B_NONE;
    {
        double rms = got ? sqrt(sum2 / got) : 0;
        HDS_INFO("[mictest] %s: %u callbacks, %u samples in %.1f s (%.0f Hz), first data after %.0f ms, %u dropped, "
                 "peak %d (%.1f dBFS), rms %.1f dBFS", name, s_blocks - b0, s_samples - s0, (ms_now() - t0) / 1000.0,
                 (s_samples - s0) / ((ms_now() - t0) / 1000.0), firstAt, s_dropped - d0, peak,
                 peak ? 20.0 * log10(peak / 32768.0) : -999.0, rms > 0 ? 20.0 * log10(rms / 32768.0) : -999.0);
    }
    if (backend == XB_MIC_B_XHV)
        HDS_INFO("[mictest] %s: XHV2 raw bytes per port %u %u %u %u", name, s_xhvBytes[0] - xb0[0], s_xhvBytes[1] - xb0[1],
                 s_xhvBytes[2] - xb0[2], s_xhvBytes[3] - xb0[3]);
    if (len)
    {
        _snprintf(path, sizeof(path) - 1, "game:\\logs\\mic_%s.wav", name);
        path[sizeof(path) - 1] = 0;
        if (hds_wav_write_mono16(path, buf, len, XB_MIC_RATE) == 0) HDS_INFO("[mictest] %s written (%u samples)", path, len);
    }
    free(buf);
}

void xb_mic_test(int seconds, int force)
{
    XbMicConfig keep = s_cfg;
    DWORD raw = 0;
    double t;
    int i, st;
    if (!s_init) xb_mic_init();
    if (!module_load())
    {
        HDS_INFO("[mictest] no module: %s, error %ld", xb_mic_state_name(s_modState), s_modErr);
        return;
    }
    if (seconds < 1) seconds = 1;
    if (seconds > 60) seconds = 60;
    stop_all();
    HDS_INFO("[mictest] start: %d s a device, capture threads on hardware thread %d", seconds, s_cfg.cpu);

    // 1. Kinect through NuiAudio
    t = ms_now();
    st = nui_hw(&raw);
    HDS_INFO("[mictest] XNuiGetHardwareStatus %08lX (%s) in %.2f ms; NuiAudioIsCalibrationValid %d", (unsigned long)raw,
             xb_mic_state_name(st), ms_now() - t, (int)s_api->nuiCalibrationValid());
    for (i = 0; i < 2; i++)
    {
        const char *name = i ? "kinect_speech" : "kinect";
        HRESULT hr;
        if (st != XB_MIC_ST_READY && !force)
        {
            HDS_INFO("[mictest] %s: no Kinect ready, NuiAudioCreate not called (mictestforce=1 calls it)", name);
            continue;
        }
        s_cfg.pipeline = i;
        t = ms_now();
        hr = nui_start();
        HDS_INFO("[mictest] %s: NuiAudioCreate %08lX in %.1f ms", name, (unsigned long)hr, ms_now() - t);
        if (SUCCEEDED(hr))
        {
            test_capture(name, XB_MIC_B_NUI, seconds, 0);
            if (s_nuiErr) HDS_INFO("[mictest] %s: error callback %08lX", name, (unsigned long)s_nuiErr);
            t = ms_now();
            nui_stop();
            HDS_INFO("[mictest] %s: released in %.1f ms", name, ms_now() - t);
        }
    }
    s_cfg.pipeline = keep.pipeline;

    // 2. XHV2: headset and the Kinect's shared mic
    t = ms_now();
    {
        HRESULT hr = xhv_start();
        HDS_INFO("[mictest] XHV2CreateEngine %08lX in %.1f ms", (unsigned long)hr, ms_now() - t);
        if (SUCCEEDED(hr))
        {
            int head = -1, shared = -1;
            Sleep(100);   // IsHeadsetPresent is valid 20 ms after RegisterLocalTalker
            t = ms_now();
            xhv_poll(&head, &shared);
            HDS_INFO("[mictest] XHV2 ports (talker hr / headset / shared mic): 0 %08lX %d %d, 1 %08lX %d %d, 2 %08lX %d %d, "
                     "3 %08lX %d %d (poll %.2f ms)", (unsigned long)s_xhvTalkerHr[0], s_xhvHead[0], s_xhvShared[0],
                     (unsigned long)s_xhvTalkerHr[1], s_xhvHead[1], s_xhvShared[1], (unsigned long)s_xhvTalkerHr[2],
                     s_xhvHead[2], s_xhvShared[2], (unsigned long)s_xhvTalkerHr[3], s_xhvHead[3], s_xhvShared[3], ms_now() - t);
            if (head >= 0) test_capture("headset", XB_MIC_B_XHV, seconds, 0);
            else HDS_INFO("[mictest] headset: none on any port");
            if (shared >= 0) test_capture("kinect_xhv", XB_MIC_B_XHV, seconds, 1);
            else HDS_INFO("[mictest] kinect_xhv: no shared mic on any port");
            if (head < 0 && shared < 0)
            {
                // raw callbacks may come without a headset flag: count them over a second
                u32 b[4];
                for (i = 0; i < 4; i++) b[i] = s_xhvBytes[i];
                Sleep(1000);
                HDS_INFO("[mictest] XHV2 raw bytes in 1 s with no device reported: %u %u %u %u", s_xhvBytes[0] - b[0],
                         s_xhvBytes[1] - b[1], s_xhvBytes[2] - b[2], s_xhvBytes[3] - b[3]);
            }
            t = ms_now();
            xhv_stop();
            HDS_INFO("[mictest] XHV2 released in %.1f ms", ms_now() - t);
        }
    }

    // 3. USB / wireless microphone through XMic
    for (i = 0; i < 4; i++)
    {
        t = ms_now();
        s_xmStatus[i] = s_api->micStatus(XInput2MicDevice((DWORD)i));
        HDS_INFO("[mictest] XMicGetStatus(port %d) = %u in %.2f ms", i, (unsigned)s_xmStatus[i], ms_now() - t);
    }
    t = ms_now();
    if (xm_start() == 0)
    {
        double w = ms_now();
        while (!s_xmStarted && ms_now() - w < 1500) Sleep(10);
        HDS_INFO("[mictest] XMic thread started in %.1f ms; microphone %s (port %d, %d Hz%s), last error %lu", w - t,
                 s_xmStarted ? "started" : "none", s_xmPort, s_xmRate, s_xmWireless ? ", wireless" : "", (unsigned long)s_xmErr);
        if (s_xmStarted) test_capture("usb", XB_MIC_B_XMIC, seconds, 0);
        t = ms_now();
        xm_stop();
        HDS_INFO("[mictest] XMic thread stopped in %.1f ms", ms_now() - t);
    }
    else
        HDS_WARN("[mictest] cannot create the XMic thread");

    stop_all();
    s_cfg = keep;
    s_logState = -1;
    s_pollIn = 0;
    HDS_INFO("[mictest] done");
}
