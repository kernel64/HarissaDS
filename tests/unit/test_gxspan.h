// HarissaDS - GPU exact 3D path check (test_gxspan.cpp), also run by hdstest --span-check.
#ifndef TEST_GXSPAN_H
#define TEST_GXSPAN_H

#include "../../core/ds/hds_gx.h"

struct GxSpanCheckStats
{
    u64 polys, records, pixels;       // polygons with pixels, records, covered pixels compared
    u64 missing, extra, outside;      // coverage: rasterizer pixels the model misses / adds / outside the drawn rectangle
    u64 depth, colour, texcoord, texel, cov, edge;
    u64 big, bad;                     // pixels past the kernel's exact range; record lines left out
    u64 zrange;                       // depth values outside 24 bits (compared clamped: the GPU's depth buffer clamps)
};

// Every polygon of the job against the rasterizer (with the twin's current reciprocal
// mode, hds_gx_span_rcp_mode): adds to st, returns the new mismatch count.
u64 gx_span_check(const HdsGxRenderIn *in, GxSpanCheckStats *st);
void gx_span_report(const char *name, const GxSpanCheckStats *st);

#endif
