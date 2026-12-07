// HarissaDS - (from HarissaDS / Harissa64 V2) XAudio2 output (see xb_audio.h).
//
// Continuity, as V1 does it (xenon/xbox360_audio.cpp on master):
//  - Rate control: when the emulation runs a little slow (or fast), the
//    playback rate is steered toward a TARGET_MS fill of the queue with
//    SetFrequencyRatio (RATE_MIN..RATE_MAX, smoothed per submit), so a few
//    percent of speed difference stretches the sound instead of cutting it.
//    The fill is measured just before each submit.
//  - Re-buffering: after an underrun the voice is paused until START_MS is
//    queued again, which turns many tiny gaps into one short pause.
#include "xb_audio.h"

#include <xtl.h>
#include <xaudio2.h>
#include <math.h>
#include <string.h>

#include "../../core/common/hds_log.h"

#define SLOTS 64   // one game buffer (~23 ms) per slot: 500 ms of margin needs ~22
#define SLOT_BYTES 16384
static int s_targetMs = XB_AUDIO_DEFAULT_MS;   // fill the rate control aims for (the pacing threshold)
#define TARGET_MS s_targetMs
#define START_MS (s_targetMs * 3 / 5)          // queued before (re)starting playback
#define RATE_GAIN 0.10f                    // rate change at an empty queue
#define RATE_MIN 0.90f
#define RATE_MAX 1.02f
#define RATE_SMOOTH 0.05f                  // per submit, to avoid audible wobble

static IXAudio2 *s_xa;
static IXAudio2MasteringVoice *s_master;
static IXAudio2SourceVoice *s_voice;
static int s_volume = 100;          // xb_audio_set_volume (kept across voices)
static u32 s_rate;
static u8 s_slots[SLOTS][SLOT_BYTES];
static int s_next;
static DWORD s_lastSubmit;
static XbAudioStats s_stats;
static u64 s_framesSubmitted;
static int s_playing;
static float s_ratio, s_ratioApplied;
static u64 s_periodFrames;   // frames submitted since the last stats reset

// ---- Time stretching (harissacube.ini audiostretch=1) ----
// When the emulation runs below full speed it makes less sound than the
// voice plays: the queue runs dry and the sound cuts. The game's sound is
// stretched instead, pitch kept (WSOLA: segments of STR_N frames placed
// STR_N - STR_OV apart in the output, each taken where it best continues
// the previous one, cross-faded over STR_OV frames). The tempo (output
// frames per input frame) follows the queue: 1 at full speed (fill at the
// goal), up to STR_MAX when the queue is empty.
static int s_stretch;
#define STR_N 1024
#define STR_OV 256
#define STR_SEEK 160
#define STR_HS (STR_N - STR_OV)
#define STR_IN 16384      // input frames kept
#define STR_MAX 2.5f
static s16 s_in[STR_IN * 2];
static u32 s_inLen;       // frames in s_in
static float s_inPos;     // the next segment's nominal start in s_in
static s16 s_tail[STR_OV * 2];
static int s_haveTail;
static float s_tempo = 1.0f;
static s16 s_out[(STR_HS + 16) * 2 * 8];

void xb_audio_set_stretch(int on) { s_stretch = on; }

// The input offset (around pos) whose first STR_OV frames best match the tail.
static u32 stretch_seek(u32 pos)
{
    u32 lo = pos > STR_SEEK ? pos - STR_SEEK : 0, hi = pos + STR_SEEK, best = pos, k, i;
    float bestScore = -1e30f;
    if (!s_haveTail) return pos;
    if (hi + STR_N > s_inLen) hi = s_inLen > STR_N ? s_inLen - STR_N : 0;
    for (k = lo; k <= hi; k += 2)
    {
        const s16 *a = s_in + 2 * k;
        float dot = 0, en = 1;
        for (i = 0; i < STR_OV; i += 4)
        {
            float x = (float)a[2 * i] + (float)a[2 * i + 1], y = (float)s_tail[2 * i] + (float)s_tail[2 * i + 1];
            dot += x * y;
            en += x * x;
        }
        dot /= sqrtf(en);
        if (dot > bestScore)
        {
            bestScore = dot;
            best = k;
        }
    }
    return best;
}

// Stretched frames into s_out (at most maxSeg segments); returns the frames made.
static u32 stretch_run(u32 maxSeg)
{
    u32 made = 0, seg = 0, i;
    while (seg < maxSeg && (u32)s_inPos + STR_SEEK + STR_N <= s_inLen)
    {
        u32 start = stretch_seek((u32)s_inPos);
        const s16 *a = s_in + 2 * start;
        s16 *o = s_out + 2 * made;
        if (s_haveTail)
            for (i = 0; i < STR_OV; i++)
            {
                float w = (float)i / (float)STR_OV;
                o[2 * i] = (s16)((float)s_tail[2 * i] * (1.0f - w) + (float)a[2 * i] * w);
                o[2 * i + 1] = (s16)((float)s_tail[2 * i + 1] * (1.0f - w) + (float)a[2 * i + 1] * w);
            }
        else
            memcpy(o, a, STR_OV * 4);
        memcpy(o + 2 * STR_OV, a + 2 * STR_OV, (STR_HS - STR_OV) * 4);
        memcpy(s_tail, a + 2 * STR_HS, STR_OV * 4);
        s_haveTail = 1;
        made += STR_HS;
        s_inPos += (float)STR_HS / s_tempo;
        seg++;
    }
    // drop the input before what the next search may look at
    if ((u32)s_inPos > STR_SEEK + 64)
    {
        u32 drop = (u32)s_inPos - STR_SEEK - 64;
        memmove(s_in, s_in + 2 * drop, (s_inLen - drop) * 4);
        s_inLen -= drop;
        s_inPos -= (float)drop;
    }
    return made;
}

static void submit_frames(const u8 *samples, u32 len);

int xb_audio_init(void)
{
    if (FAILED(XAudio2Create(&s_xa, 0, XAUDIO2_DEFAULT_PROCESSOR)))
    {
        HDS_ERROR("[audio] XAudio2Create failed");
        s_xa = NULL;
        return -1;
    }
    if (FAILED(s_xa->CreateMasteringVoice(&s_master, XAUDIO2_DEFAULT_CHANNELS, XAUDIO2_DEFAULT_SAMPLERATE, 0, 0, NULL)))
    {
        HDS_ERROR("[audio] CreateMasteringVoice failed");
        s_master = NULL;
        return -1;
    }
    return 0;
}

static void destroy_voice(void)
{
    if (s_voice)
    {
        s_voice->Stop(0);
        s_voice->FlushSourceBuffers();
        s_voice->DestroyVoice();
        s_voice = NULL;
    }
}

void xb_audio_shutdown(void)
{
    destroy_voice();
    if (s_master) { s_master->DestroyVoice(); s_master = NULL; }
    if (s_xa) { s_xa->Release(); s_xa = NULL; }
}

static int create_voice(u32 rate)
{
    WAVEFORMATEX wf;
    destroy_voice();
    memset(&wf, 0, sizeof(wf));
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = rate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = rate * 4;
    if (FAILED(s_xa->CreateSourceVoice(&s_voice, &wf, 0, XAUDIO2_MAX_FREQ_RATIO, NULL, NULL, NULL)))
    {
        HDS_ERROR("[audio] CreateSourceVoice(%u Hz) failed", rate);
        s_voice = NULL;
        return -1;
    }
    if (s_volume != 100) s_voice->SetVolume(s_volume / 100.0f, XAUDIO2_COMMIT_NOW);
    // Not started: playback begins once START_MS is queued.
    s_rate = rate;
    s_framesSubmitted = 0;
    s_playing = 0;
    s_ratio = s_ratioApplied = 1.0f;
    HDS_INFO("[audio] voice at %u Hz", rate);
    return 0;
}

// Stereo frames queued and not played yet; *queued = buffers still held by the voice.
static u32 pending_frames(u32 *queued)
{
    XAUDIO2_VOICE_STATE vs;
    s_voice->GetState(&vs);
    *queued = vs.BuffersQueued;
    return vs.SamplesPlayed >= s_framesSubmitted ? 0 : (u32)(s_framesSubmitted - vs.SamplesPlayed);
}

void xb_audio_sink(void *user, const u8 *samples, u32 len, u32 rate)
{
    (void)user;
    if (!s_xa || !s_master || len == 0 || rate < 4000 || rate > 96000) return;
    if (!s_voice || rate != s_rate)
    {
        if (create_voice(rate)) return;
        s_inLen = 0;
        s_inPos = 0;
        s_haveTail = 0;
        s_tempo = 1.0f;
    }
    if (s_stretch)
    {
        u32 frames = len / 4, queued, pending, made;
        float goal, fill, t;
        if (frames > STR_IN - s_inLen)
        {
            // (cannot keep up: start again from this buffer)
            s_inLen = 0;
            s_inPos = 0;
            s_haveTail = 0;
        }
        if (frames > STR_IN) frames = STR_IN;
        memcpy(s_in + 2 * s_inLen, samples, frames * 4);
        s_inLen += frames;
        // tempo from the queue: 1 at the goal (half the target) or more, up to STR_MAX when empty
        pending = pending_frames(&queued);
        goal = (float)(s_rate * TARGET_MS / 1000) * 0.5f;
        fill = (float)pending / goal;
        t = fill >= 1.0f ? 1.0f : 1.0f + (STR_MAX - 1.0f) * (1.0f - fill);
        s_tempo += (t - s_tempo) * 0.1f;
        made = stretch_run(8);
        if (made) submit_frames((const u8 *)s_out, made * 4);
        return;
    }
    submit_frames(samples, len);
}

// Queues len bytes of stereo frames on the voice (the rate control, unless stretching).
static void submit_frames(const u8 *samples, u32 len)
{
    XAUDIO2_BUFFER b;
    u32 queued, pending, frames;
    while (len > SLOT_BYTES)
    {
        submit_frames(samples, SLOT_BYTES);
        samples += SLOT_BYTES;
        len -= SLOT_BYTES;
    }
    pending = pending_frames(&queued);
    if (s_playing && queued == 0)
    {
        // Ran dry: pause and build a small reserve before playing again.
        s_voice->Stop(0);
        s_playing = 0;
        s_stats.underruns++;
    }
    if (queued >= SLOTS - 1) { s_stats.dropped++; return; }   // full: drop rather than overwrite a queued slot
    if (len > SLOT_BYTES) len = SLOT_BYTES;
    len &= ~3u;
    frames = len / 4;
    memcpy(s_slots[s_next], samples, len);
    memset(&b, 0, sizeof(b));
    b.AudioBytes = len;
    b.pAudioData = s_slots[s_next];
    s_voice->SubmitSourceBuffer(&b, NULL);
    s_next = (s_next + 1) % SLOTS;
    s_framesSubmitted += frames;
    s_periodFrames += frames;
    s_stats.buffers++;
    s_lastSubmit = GetTickCount();

    if (!s_playing)
    {
        if (pending + frames >= s_rate * START_MS / 1000 || queued + 1 >= SLOTS - 1)
        {
            s_voice->Start(0, XAUDIO2_COMMIT_NOW);
            s_playing = 1;
        }
        return;
    }
    if (!s_stretch)
    {
        // Rate control on the fill before this submit.
        float fill = (float)pending / (float)(s_rate * TARGET_MS / 1000);
        float target = 1.0f + RATE_GAIN * (fill - 1.0f);
        if (target < RATE_MIN) target = RATE_MIN;
        if (target > RATE_MAX) target = RATE_MAX;
        s_ratio += (target - s_ratio) * RATE_SMOOTH;
        if (fabsf(s_ratio - s_ratioApplied) > 0.002f)
        {
            s_voice->SetFrequencyRatio(s_ratio, XAUDIO2_COMMIT_NOW);
            s_ratioApplied = s_ratio;
        }
        s_stats.ratioPermille = (u32)(s_ratio * 1000.0f + 0.5f);
        s_stats.fillMs = (u32)((u64)pending * 1000 / s_rate);
    }
}

int xb_audio_queued_ms(void)
{
    u32 queued, pending;
    if (!s_voice || GetTickCount() - s_lastSubmit > 250) return -1;
    pending = pending_frames(&queued);
    // A paused voice does not drain: never make the emulation wait on it.
    if (!s_playing) return 0;
    return (int)((u64)pending * 1000 / s_rate);
}

void xb_audio_stats(XbAudioStats *out, int reset)
{
    static u64 lastPlayed;
    static LARGE_INTEGER freq;
    static u64 lastTick;
    LARGE_INTEGER t;
    u64 now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    now = (u64)t.QuadPart * 1000 / (u64)freq.QuadPart;   // ms of real time (GetTickCount falls behind on the console)
    u64 played = 0;
    if (s_voice)
    {
        XAUDIO2_VOICE_STATE vs;
        s_voice->GetState(&vs);
        played = vs.SamplesPlayed;
    }
    s_stats.playedHz = (lastTick && now != lastTick && played >= lastPlayed) ? (u32)((played - lastPlayed) * 1000 / (now - lastTick)) : 0;
    s_stats.submittedHz = (lastTick && now != lastTick) ? (u32)(s_periodFrames * 1000 / (now - lastTick)) : 0;
    *out = s_stats;
    if (reset) { lastPlayed = played; lastTick = now; s_periodFrames = 0; }
    if (reset)
    {
        u32 ratio = s_stats.ratioPermille, fill = s_stats.fillMs;
        memset(&s_stats, 0, sizeof(s_stats));
        s_stats.ratioPermille = ratio;
        s_stats.fillMs = fill;
    }
}

void xb_audio_set_target_ms(int ms)
{
    s_targetMs = ms < 40 ? 40 : ms > 500 ? 500 : ms;
}

int xb_audio_target_ms(void) { return s_targetMs; }

void xb_audio_set_volume(int percent)
{
    s_volume = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    if (s_voice) s_voice->SetVolume(s_volume / 100.0f, XAUDIO2_COMMIT_NOW);
}
