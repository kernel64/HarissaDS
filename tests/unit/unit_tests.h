#ifndef HDS_UNIT_TESTS_H
#define HDS_UNIT_TESTS_H

#include "../../core/common/hds_test.h"

// Runs every unit test; returns the number of failed checks.
int hds_run_all_unit_tests(int *testsOut, int *checksOut);

#endif
