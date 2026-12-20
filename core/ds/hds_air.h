// HarissaDS - what carries Wi-Fi frames between consoles (docs/WIRELESS_PLAN.md). The Wi-Fi unit (hds_wifi.cpp) only
// knows this interface; behind it: two machines in one process (tests), later other consoles over the network.
// Without one attached (the default) the unit is a console that finds nobody, exactly as before.
//
// Clock: every frame carries its sender's "air time" (microseconds). A console that joined a host runs on the HOST's air
// time and never past the horizon the host has promised nothing before: it then waits (recv, wait = 1) for the host's
// next frame or tick. The host in turn stops its emulated time while it waits for the replies to a CMD. So the games see
// the delays of real consoles side by side, whatever the link's own delay.
#ifndef HDS_AIR_H
#define HDS_AIR_H

#include "../common/hds_types.h"

struct HdsDs;

enum HdsAirType
{
    HDS_AIR_DATA = 0,   // any frame but the three below (beacons, association, data)
    HDS_AIR_CMD,        // host: multiplay CMD
    HDS_AIR_REPLY,      // client: its answer to a CMD (len 0: it was not listening, nothing on the air)
    HDS_AIR_ACK,        // host: closes a CMD exchange
    HDS_AIR_TICK,       // host: nothing sent up to time + ahead
    HDS_AIR_LINK,       // client `aid` now follows the host's clock
    HDS_AIR_UNLINK      // it no longer does / the host stopped
};

#define HDS_AIR_MAX 2376   // longest frame (header + body + FCS)

struct HdsAirFrame
{
    u8 type, channel;    // channel 0: not known (matches any)
    u8 rate2;            // 2 Mbit/s (else 1 Mbit/s)
    u8 aid;              // REPLY, LINK, UNLINK: the client's association number
    u16 len;             // bytes of data, FCS included (its 4 bytes are 0)
    u64 time;            // air time at which the data starts
    u32 ahead;           // ACK: us after its end, TICK: us after `time`, in which the host expects to send nothing
                         // REPLY: us between the game arming it and the CMD's end (statistics)
    u8 data[HDS_AIR_MAX];
};

struct HdsAir
{
    void *user;
    void (*send)(void *user, const HdsAirFrame *f);
    // The next frame for this console, whose air time is `now`. wait = 0: 1 a frame, 0 none (REPLY frames never).
    // wait = 1 (it follows a host and has reached its horizon): blocks for the host's next frame; -1 the host is gone.
    int (*recv)(void *user, u64 now, int wait, HdsAirFrame *f);
    // Host: the REPLY frames for the CMD sent at `time`, from the clients in `mask` (bit = aid); blocks until each has
    // answered, unlinked or is gone. A client just accepted (association response sent) counts although its LINK is still
    // on its way: the carrier decides how long it waits for that. out[aid]; returns the mask of those with a frame.
    u16 (*replies)(void *user, u64 time, u16 mask, HdsAirFrame *out);
};

// Attaches (or detaches, NULL) the carrier. Emulation thread only, between frames. A save state loaded or a reset while
// attached drops the link (the game sees its partner leave). Returns 0, -1 out of memory.
int hds_ds_set_air(HdsDs *ds, const HdsAir *air);
// Following a host's clock (a save state, rewind or fast forward would break the game).
int hds_ds_air_linked(const HdsDs *ds);
// This console's air time now.
u64 hds_ds_air_time(HdsDs *ds);

struct HdsAirStats
{
    u32 sent[4], received, filtered, overflow;   // frames by type DATA .. ACK; into the RX buffer; refused by its filters; buffer full
    u32 dropped;                 // host frames that came while this console was not listening
    u32 late;                    // host frames stamped before the moment this console had reached
    u32 lateUs;                  // the worst of them
    u32 replyFails;              // CMDs a linked client did not answer
    u32 armed, armedChanged;     // replies sent; of these, contents changed after the game armed them
    u32 armedMinUs;              // the shortest time between arming and sending
};
void hds_ds_air_stats(const HdsDs *ds, HdsAirStats *s);

#endif
