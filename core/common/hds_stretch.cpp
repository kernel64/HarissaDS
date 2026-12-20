// HarissaDS - time stretching of the game's sound (hds_stretch.h).
#include "hds_stretch.h"

#include <math.h>
#include <string.h>

#define PIECE (HDS_STRETCH_HOP + HDS_STRETCH_FADE)   // input a piece needs, with the next one's fade

void hds_stretch_reset(HdsStretch *s)
{
    s->len = 0;
    s->next = 0;
    s->pos = 0;
    s->pieces = 0;
}

// Drops the input before what the next search may look at.
static void trim(HdsStretch *s, u32 extra)
{
    u32 keep = HDS_STRETCH_SEEK + 8, at = (u32)s->pos < s->next ? (u32)s->pos : s->next, drop;
    drop = at > keep ? at - keep : 0;
    if (s->len - drop + extra > HDS_STRETCH_IN) drop = s->len + extra - HDS_STRETCH_IN;
    if (drop > s->len) drop = s->len;
    if (!drop) return;
    memmove(s->in, s->in + 2 * drop, (s->len - drop) * 4);
    memmove(s->mono, s->mono + drop, (s->len - drop) * sizeof(float));
    s->len -= drop;
    s->next = s->next > drop ? s->next - drop : 0;
    s->pos = s->pos > drop ? s->pos - drop : 0;
}

void hds_stretch_push(HdsStretch *s, const s16 *frames, u32 count)
{
    u32 i;
    if (count > HDS_STRETCH_IN / 2)
    {
        frames += 2 * (count - HDS_STRETCH_IN / 2);
        count = HDS_STRETCH_IN / 2;
    }
    if (s->len + count > HDS_STRETCH_IN / 2) trim(s, count);
    memcpy(s->in + 2 * s->len, frames, count * 4);
    for (i = 0; i < count; i++) s->mono[s->len + i] = (float)((int)frames[2 * i] + (int)frames[2 * i + 1]);
    s->len += count;
}

// How well the input at b continues the output (the input at a), every `step` frames of the fade.
static float likeness(const float *a, const float *b, u32 step)
{
    float dot = 0, energy = 1;
    u32 i;
    for (i = 0; i < HDS_STRETCH_FADE; i += step)
    {
        dot += a[i] * b[i];
        energy += b[i] * b[i];
    }
    return dot / sqrtf(energy);
}

// The start near pos whose beginning best matches the input at s->next: every 4th place, then around the best.
static u32 seek(const HdsStretch *s, u32 pos)
{
    const float *ref = s->mono + s->next;
    u32 lo = pos > HDS_STRETCH_SEEK ? pos - HDS_STRETCH_SEEK : 0, hi = pos + HDS_STRETCH_SEEK, best = pos, k, b;
    float top;
    if (s->next >= lo && s->next <= hi) return s->next;   // the natural continuation is near enough: no cut
    top = likeness(ref, s->mono + pos, 4);
    for (k = lo; k <= hi; k += 4)
    {
        float v = likeness(ref, s->mono + k, 4);
        if (v > top) { top = v; best = k; }
    }
    b = best;
    top = likeness(ref, s->mono + b, 2);
    for (k = b > lo + 3 ? b - 3 : lo; k <= b + 3 && k <= hi; k++)
    {
        float v = likeness(ref, s->mono + k, 2);
        if (v > top) { top = v; best = k; }
    }
    return best;
}

u32 hds_stretch_pull(HdsStretch *s, float tempo, s16 *out, u32 max)
{
    u32 made = 0, i;
    if (tempo <= 1.0f)
    {
        made = s->len - s->next;
        if (made > max) made = max;
        memcpy(out, s->in + 2 * s->next, made * 4);
        s->next += made;
        s->pos = s->next;
        return made;
    }
    if (tempo > HDS_STRETCH_MAX) tempo = HDS_STRETCH_MAX;
    while (made + HDS_STRETCH_HOP <= max && s->next + HDS_STRETCH_FADE <= s->len
           && (u32)s->pos + HDS_STRETCH_SEEK + PIECE <= s->len)
    {
        u32 start = seek(s, (u32)s->pos);
        const s16 *from = s->in + 2 * s->next, *to = s->in + 2 * start;
        s16 *o = out + 2 * made;
        if (start != s->next)
        {
            for (i = 0; i < HDS_STRETCH_FADE; i++)
            {
                int w = (int)i;
                o[2 * i] = (s16)((from[2 * i] * (HDS_STRETCH_FADE - w) + to[2 * i] * w) / HDS_STRETCH_FADE);
                o[2 * i + 1] = (s16)((from[2 * i + 1] * (HDS_STRETCH_FADE - w) + to[2 * i + 1] * w) / HDS_STRETCH_FADE);
            }
            memcpy(o + 2 * HDS_STRETCH_FADE, to + 2 * HDS_STRETCH_FADE, (HDS_STRETCH_HOP - HDS_STRETCH_FADE) * 4);
            s->pieces++;
        }
        else
            memcpy(o, to, HDS_STRETCH_HOP * 4);
        made += HDS_STRETCH_HOP;
        s->next = start + HDS_STRETCH_HOP;
        s->pos += HDS_STRETCH_HOP / (double)tempo;
    }
    return made;
}

void hds_stretch_pace_reset(HdsStretchPace *p)
{
    p->real = p->made = 0;
    p->tempo = 1.0f;
}

float hds_stretch_pace(HdsStretchPace *p, float madeMs, float realMs, float queueMs, float levelMs)
{
    float t;
    if (realMs > 250.0f) realMs = madeMs;   // a pause (menu, loading), not the game's speed
    p->real = p->real * 0.85f + realMs;
    p->made = p->made * 0.85f + madeMs;
    t = p->made > 0 ? p->real / p->made : 1.0f;
    if (t < 1.0f) t = 1.0f;                 // ahead: the queue fills, the caller waits
    t *= 1.0f + 0.5f * (1.0f - queueMs / levelMs);
    if (t < 1.005f) t = 1.0f;
    if (t > HDS_STRETCH_MAX) t = HDS_STRETCH_MAX;
    p->tempo = t;
    return t;
}
