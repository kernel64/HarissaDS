// Controller mapping (core/common/hds_padmap.cpp).
#include <string.h>

#include "../../core/common/hds_padmap.h"
#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_ds.h"

#define SRC(x) (1u << HDS_PAD_##x)
#define ACT(x) ((u64)1 << HDS_ACT_##x)

void test_padmap(HdsTestContext *ctx)
{
    HdsPadMap m, m2;
    HdsPadState s;
    HdsPadOut o;
    static char text[4096];
    char label[96];
    int i;

    // by position: pad A = DS B
    hds_padmap_default(&m, 0);
    hds_padmap_reset(&s);
    hds_padmap_step(&m, &s, SRC(A) | SRC(DUP) | SRC(LSLEFT), &o);
    HDS_CHECK_EQ(ctx, o.keys, HDS_KEY_B | HDS_KEY_UP | HDS_KEY_LEFT);
    hds_padmap_default(&m, 1);
    hds_padmap_step(&m, &s, SRC(A), &o);
    HDS_CHECK_EQ(ctx, o.keys, HDS_KEY_A);

    // BACK held: no DS keys; BACK+RB = quick save, RB does not reach the game; the menu does not open
    hds_padmap_reset(&s);
    hds_padmap_step(&m, &s, SRC(BACK), &o);
    HDS_CHECK_EQ(ctx, o.keys, 0);
    HDS_CHECK(ctx, !(o.pressed & ACT(MENU)));
    hds_padmap_step(&m, &s, SRC(BACK) | SRC(RB), &o);
    HDS_CHECK(ctx, (o.pressed & ACT(QSAVE)) != 0);
    HDS_CHECK_EQ(ctx, o.keys, 0);
    hds_padmap_step(&m, &s, SRC(BACK) | SRC(RB), &o);
    HDS_CHECK(ctx, !(o.pressed & ACT(QSAVE)));          // once per press
    hds_padmap_step(&m, &s, SRC(RB), &o);               // BACK let go first: no menu
    HDS_CHECK(ctx, !(o.pressed & ACT(MENU)));
    HDS_CHECK_EQ(ctx, o.keys, HDS_KEY_R);
    hds_padmap_step(&m, &s, 0, &o);
    HDS_CHECK(ctx, !(o.pressed & ACT(MENU)));
    // BACK alone, released: the menu
    hds_padmap_step(&m, &s, SRC(BACK), &o);
    HDS_CHECK(ctx, !(o.pressed & ACT(MENU)));
    hds_padmap_step(&m, &s, 0, &o);
    HDS_CHECK(ctx, (o.pressed & ACT(MENU)) != 0);
    hds_padmap_step(&m, &s, 0, &o);
    HDS_CHECK(ctx, !(o.pressed & ACT(MENU)));

    // after a menu: the BACK still held does not open it again, A held gives no new press
    hds_padmap_step(&m, &s, SRC(BACK), &o);
    hds_padmap_resume(&s);
    hds_padmap_step(&m, &s, SRC(BACK) | SRC(L3), &o);
    HDS_CHECK(ctx, !(o.pressed & ACT(FFWD)));
    hds_padmap_step(&m, &s, 0, &o);
    HDS_CHECK(ctx, !(o.pressed & ACT(MENU)));
    hds_padmap_step(&m, &s, SRC(BACK), &o);
    hds_padmap_step(&m, &s, 0, &o);
    HDS_CHECK(ctx, (o.pressed & ACT(MENU)) != 0);

    // touch (RT) is held, not a key; L3 toggles fast forward on its press
    hds_padmap_step(&m, &s, SRC(RT) | SRC(L3), &o);
    HDS_CHECK(ctx, (o.active & ACT(TOUCH)) != 0);
    HDS_CHECK(ctx, (o.pressed & ACT(FFWD)) != 0);
    HDS_CHECK_EQ(ctx, o.keys, 0);

    // turbo on DS A, rate 2: on 2 frames, off 2
    m.turbo = 1u << HDS_ACT_A;
    m.turboRate = 2;
    hds_padmap_reset(&s);
    {
        u16 seq[8];
        for (i = 0; i < 8; i++)
        {
            hds_padmap_step(&m, &s, SRC(A), &o);
            seq[i] = o.keys;
        }
        HDS_CHECK_EQ(ctx, seq[0], HDS_KEY_A);
        HDS_CHECK_EQ(ctx, seq[1], HDS_KEY_A);
        HDS_CHECK_EQ(ctx, seq[2], 0);
        HDS_CHECK_EQ(ctx, seq[3], 0);
        HDS_CHECK_EQ(ctx, seq[4], HDS_KEY_A);
    }

    // profile text round trip
    m.bind[HDS_ACT_Y][0].a = HDS_PAD_LT;
    m.bind[HDS_ACT_Y][0].b = HDS_PAD_X;
    m.bind[HDS_ACT_Y][1].a = HDS_PAD_RSUP;
    m.cursor = HDS_CURSOR_LEFT;
    m.cursorSpeed = 7;
    m.tapX[2] = 10;
    m.tapY[2] = 180;
    hds_padmap_format(&m, text, sizeof(text));
    hds_padmap_default(&m2, 0);
    HDS_CHECK(ctx, hds_padmap_parse(&m2, text, (u32)strlen(text)) > HDS_ACT_COUNT);
    HDS_CHECK(ctx, memcmp(&m, &m2, sizeof(m)) == 0);
    hds_padmap_binding_label(&m, HDS_ACT_Y, label, sizeof(label));
    HDS_CHECK(ctx, strcmp(label, "LT + X, Right stick up") == 0);
    hds_padmap_binding_label(&m, HDS_ACT_FFWD_HOLD, label, sizeof(label));
    HDS_CHECK(ctx, strcmp(label, "None") == 0);

    // hand-written lines: spaces, case, comments, CRLF, unknown tokens leave the binding alone
    {
        static const char t2[] = "  A = dleft | Back+RB  # comment\r\nb=FOO\r\nturbo=b,x\nshot=none\nTap1Pos=5,6\n";
        hds_padmap_default(&m, 0);
        hds_padmap_parse(&m, t2, (u32)strlen(t2));
        HDS_CHECK_EQ(ctx, m.bind[HDS_ACT_A][0].a, HDS_PAD_DLEFT);
        HDS_CHECK_EQ(ctx, m.bind[HDS_ACT_A][0].b, 0);
        HDS_CHECK_EQ(ctx, m.bind[HDS_ACT_A][1].a, HDS_PAD_BACK);
        HDS_CHECK_EQ(ctx, m.bind[HDS_ACT_A][1].b, HDS_PAD_RB);
        HDS_CHECK_EQ(ctx, m.bind[HDS_ACT_B][0].a, HDS_PAD_A);   // unchanged
        HDS_CHECK_EQ(ctx, m.turbo, (1u << HDS_ACT_B) | (1u << HDS_ACT_X));
        HDS_CHECK_EQ(ctx, m.bind[HDS_ACT_SHOT][0].a, 0);
        HDS_CHECK_EQ(ctx, m.tapX[0], 5);
        HDS_CHECK_EQ(ctx, m.tapY[0], 6);
    }
}
