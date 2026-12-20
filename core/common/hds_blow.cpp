// HarissaDS - blow detection for a real microphone (hds_blow.h).
#include "hds_blow.h"

#include <string.h>

#define LEVEL 60.0f      // RMS that counts as sound (-55 dBFS; a quiet room on a Kinect: 2)
#define PITCHED 0.55f    // correlation of the sound with itself one period later: voice 0.6 to 0.99, breath 0.2 to 0.4
#define LAG_MIN 20       // 400 Hz at 8 kHz
#define LAG_MAX 112      // 71 Hz
#define SPAN (HDS_BLOW_WINDOW - LAG_MAX)
#define SCORE_MAX 10
#define SCORE_ON 9       // 288 ms: longer than the "s" and "sh" of speech
#define SCORE_OFF 2

void hds_blow_reset(HdsBlow *b) { memset(b, 0, sizeof(*b)); }

static float dot(const float *a, const float *b, int n)   // n: a multiple of 4
{
    float s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    int i;
    for (i = 0; i < n; i += 4)
    {
        s0 += a[i] * b[i];
        s1 += a[i + 1] * b[i + 1];
        s2 += a[i + 2] * b[i + 2];
        s3 += a[i + 3] * b[i + 3];
    }
    return s0 + s1 + s2 + s3;
}

static int pitched(const float *x)
{
    float ea = dot(x, x, SPAN), eb = dot(x + LAG_MIN, x + LAG_MIN, SPAN);
    int lag;
    for (lag = LAG_MIN; lag <= LAG_MAX; lag++)
    {
        float d = dot(x, x + lag, SPAN);
        if (d > 0 && d * d >= PITCHED * PITCHED * ea * eb) return 1;
        if (lag < LAG_MAX) eb += x[lag + SPAN] * x[lag + SPAN] - x[lag] * x[lag];
    }
    return 0;
}

void hds_blow_push(HdsBlow *b, float sample)
{
    const float *last = b->buf + HDS_BLOW_WINDOW - HDS_BLOW_HOP;
    float level = b->scale > 0 ? LEVEL * b->scale : LEVEL;
    if (!b->haveHalf)
    {
        b->half = sample;
        b->haveHalf = 1;
        return;
    }
    b->haveHalf = 0;
    b->buf[b->n++] = (b->half + sample) * 0.5f;
    if (b->n < HDS_BLOW_WINDOW) return;
    if (dot(last, last, HDS_BLOW_HOP) < level * level * HDS_BLOW_HOP) b->score -= 1;
    else if (pitched(b->buf)) b->score -= 2;
    else b->score += 1;
    if (b->score < 0) b->score = 0;
    if (b->score > SCORE_MAX) b->score = SCORE_MAX;
    if (b->score >= SCORE_ON) b->on = 1;
    else if (b->score <= SCORE_OFF) b->on = 0;
    memmove(b->buf, b->buf + HDS_BLOW_HOP, (HDS_BLOW_WINDOW - HDS_BLOW_HOP) * sizeof(float));
    b->n = HDS_BLOW_WINDOW - HDS_BLOW_HOP;
}
