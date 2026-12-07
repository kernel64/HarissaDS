// Scripted pad input parser (core/common/hds_input_script.cpp).
#include <string.h>

#include "../../core/common/hds_input_script.h"
#include "../../core/common/hds_test.h"

void test_input_script(HdsTestContext *ctx)
{
    static const char text[] =
        "# MKDS: past the title\r\n"
        "300-305 START\n"
        "  480 A+B   # one frame\n"
        "\n"
        "500-510 touch 12,34\n"
        "505 UP touch 200,100\n"
        "600-6000 A";
    HdsInputScript s;
    u16 keys;
    int touch, x, y, line = 0;
    HDS_CHECK_EQ(ctx, hds_input_parse(&s, text, (u32)strlen(text), &line), 0);
    HDS_CHECK_EQ(ctx, s.count, 5);
    HDS_CHECK_EQ(ctx, s.lastFrame, 6000);
    hds_input_at(&s, 299, &keys, &touch, &x, &y);
    HDS_CHECK_EQ(ctx, keys, 0);
    HDS_CHECK_EQ(ctx, touch, 0);
    hds_input_at(&s, 305, &keys, &touch, &x, &y);
    HDS_CHECK_EQ(ctx, keys, 1u << 3);                 // START, last frame included
    hds_input_at(&s, 480, &keys, &touch, &x, &y);
    HDS_CHECK_EQ(ctx, keys, 3);                       // A+B
    hds_input_at(&s, 500, &keys, &touch, &x, &y);
    HDS_CHECK_EQ(ctx, touch, 1);
    HDS_CHECK_EQ(ctx, x, 12);
    HDS_CHECK_EQ(ctx, y, 34);
    hds_input_at(&s, 505, &keys, &touch, &x, &y);
    HDS_CHECK_EQ(ctx, keys, 1u << 6);                 // UP
    HDS_CHECK_EQ(ctx, x, 200);                        // the later touch wins
    HDS_CHECK_EQ(ctx, y, 100);
    hds_input_at(&s, 6000, &keys, &touch, &x, &y);
    HDS_CHECK_EQ(ctx, keys, 1);
    hds_input_free(&s);

    HDS_CHECK_EQ(ctx, hds_input_parse(&s, "10 A\n20 JUMP\n", 13, &line), -1);
    HDS_CHECK_EQ(ctx, line, 2);
    HDS_CHECK_EQ(ctx, s.count, 0);
    HDS_CHECK_EQ(ctx, hds_input_parse(&s, "30-20 A\n", 8, &line), -1);   // reversed range
    HDS_CHECK_EQ(ctx, line, 1);
    HDS_CHECK_EQ(ctx, hds_input_parse(&s, "START\n", 6, &line), -1);     // no frame
}
