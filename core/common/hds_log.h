// HarissaDS - (from HarissaCube / Harissa64 V2) logging.
//
// The core never prints directly: it formats a line and hands it to a sink
// installed by the platform layer (stdout for hdstest, a log file on the
// console). Without a sink, lines are dropped.
#ifndef HDS_LOG_H
#define HDS_LOG_H

#include "hds_types.h"

enum HdsLogLevel
{
    HDS_LOG_ERROR = 0,
    HDS_LOG_WARN = 1,
    HDS_LOG_INFO = 2,
    HDS_LOG_DEBUG = 3
};

typedef void (*HdsLogSink)(int level, const char *line);

void hds_log_set_sink(HdsLogSink sink);
void hds_log_set_level(int maxLevel);
void hds_log(int level, const char *fmt, ...);

#define HDS_ERROR(...) hds_log(HDS_LOG_ERROR, __VA_ARGS__)
#define HDS_WARN(...)  hds_log(HDS_LOG_WARN, __VA_ARGS__)
#define HDS_INFO(...)  hds_log(HDS_LOG_INFO, __VA_ARGS__)
#define HDS_DEBUG(...) hds_log(HDS_LOG_DEBUG, __VA_ARGS__)

#endif
