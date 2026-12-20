// HarissaDS - the log file, written by its own thread. A flush to the disk
// takes a few ms on the hard disk and much more on a slow USB stick, and the
// player logs a line every second: on the emulation thread that was a hitch.
#ifndef XB_LOG_H
#define XB_LOG_H

// Opens `path` (or `fallback`) and starts the writer. Lines before it are lost.
void xb_log_open(const char *path, const char *fallback);
// One line (hds_log's sink, any thread). Errors return once they are on the disk.
void xb_log_line(int level, const char *line);
// Waits until every line so far is on the disk (before a launch of another title).
void xb_log_flush(void);
void xb_log_close(void);
// The longest write + flush since the last call, in ms (what the emulation thread no longer waits for).
double xb_log_worst_ms(void);

#endif
