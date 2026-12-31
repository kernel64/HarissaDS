// Frame skip (hds_frameskip.h).
#include "hds_frameskip.h"

#define FRAME_MS (1000.0 / 59.8261)
#define LATE_MS 10.0                  // the sound queue covers less than that: a single slow frame skips nothing
#define LATE_MAX_MS (2.0 * FRAME_MS)  // time lost beyond that is lost (the sound has been stretched over it)
#define STALL_MS 250.0                // a menu, a loading: not lateness

void hds_frameskip_reset(HdsFrameSkip *s)
{
    s->late = 0;
    s->run = 0;
}

int hds_frameskip_next(HdsFrameSkip *s, int max, double elapsedMs)
{
    if (max <= 0 || elapsedMs < 0 || elapsedMs > STALL_MS)
    {
        hds_frameskip_reset(s);
        return 0;
    }
    if (max > HDS_FRAMESKIP_MAX) max = HDS_FRAMESKIP_MAX;
    s->late += elapsedMs - FRAME_MS;
    if (s->late < 0) s->late = 0;
    if (s->late > LATE_MAX_MS) s->late = LATE_MAX_MS;
    if (s->late > LATE_MS && s->run < max)
    {
        s->run++;
        return 1;
    }
    s->run = 0;
    return 0;
}
