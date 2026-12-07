#include "hds_test.h"
#include "hds_log.h"

void hds_test_fail(HdsTestContext *ctx, const char *file, int line, const char *expr)
{
    ctx->failures++;
    HDS_ERROR("[test] FAIL %s: %s:%d: %s", ctx->current, file, line, expr);
}

void hds_test_fail_u64(HdsTestContext *ctx, const char *file, int line, const char *expr, u64 got, u64 expected)
{
    ctx->failures++;
    HDS_ERROR("[test] FAIL %s: %s:%d: %s (got %08X%08X, expected %08X%08X)", ctx->current, file, line, expr,
              (u32)(got >> 32), (u32)got, (u32)(expected >> 32), (u32)expected);
}

int hds_run_unit_tests(const HdsTestCase *tests, int count, int *checksOut)
{
    HdsTestContext ctx;
    int i, failedTests = 0;
    ctx.checks = 0;
    ctx.failures = 0;
    for (i = 0; i < count; i++)
    {
        int before = ctx.failures;
        ctx.current = tests[i].name;
        tests[i].fn(&ctx);
        if (ctx.failures != before)
            failedTests++;
        HDS_INFO("[test] %-28s %s", tests[i].name, ctx.failures != before ? "FAIL" : "ok");
    }
    HDS_INFO("[test] %d tests, %d checks, %d failed checks, %d failed tests", count, ctx.checks, ctx.failures,
             failedTests);
    if (checksOut)
        *checksOut = ctx.checks;
    return ctx.failures;
}
