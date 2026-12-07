// HarissaDS - (from HarissaCube / Harissa64 V2) minimal unit test support.
//
// Tests are plain functions listed in tests/unit/unit_tests.cpp, so the same
// binary runs them on every target (host, big-endian PowerPC under QEMU, and
// the Xbox 360 build at start-up). No static registration: VS2010 and the
// XDK linker drop unreferenced objects from static libraries.
#ifndef HDS_TEST_H
#define HDS_TEST_H

#include "hds_types.h"

struct HdsTestContext
{
    int checks;
    int failures;
    const char *current;
};

typedef void (*HdsTestFn)(HdsTestContext *ctx);

struct HdsTestCase
{
    const char *name;
    HdsTestFn fn;
};

void hds_test_fail(HdsTestContext *ctx, const char *file, int line, const char *expr);
void hds_test_fail_u64(HdsTestContext *ctx, const char *file, int line, const char *expr, u64 got, u64 expected);

#define HDS_CHECK(ctx, cond) \
    do { (ctx)->checks++; if (!(cond)) hds_test_fail((ctx), __FILE__, __LINE__, #cond); } while (0)

#define HDS_CHECK_EQ(ctx, got, expected) \
    do { u64 hds_g_ = (u64)(got), hds_e_ = (u64)(expected); (ctx)->checks++; \
         if (hds_g_ != hds_e_) hds_test_fail_u64((ctx), __FILE__, __LINE__, #got " == " #expected, hds_g_, hds_e_); } while (0)

// Runs every test; returns the number of failed checks. Results go to the log.
int hds_run_unit_tests(const HdsTestCase *tests, int count, int *checksOut);

#endif
