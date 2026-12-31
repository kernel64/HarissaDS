// HarissaDS - real microphone input on the Xbox 360 (docs/MIC_PLAN.md section 5.3).
//
// Three capture backends, one at a time, all giving 16 kHz mono signed 16-bit in the console's byte order:
//  - Kinect through NuiAudio (chat pipeline: automatic gain, echo cancellation; or the speech pipeline);
//  - headsets (and the Kinect as XHV2's "shared mic") through XHV2, on an XAudio2 engine of the microphone
//    module's own (mic/xb_mic_module.h), started only while a controller port reports a voice device;
//  - USB / Xbox 360 wireless microphones through XMic (48 or 32 kHz, decimated to 16 kHz on its thread).
// Capture threads only copy into a single-producer single-consumer ring; everything else (device polling, the
// processing: DC blocker, gain, noise gate, talk gate with fades, level) runs on the main thread. Sound is never
// written anywhere but the diagnostic WAV files of mictest= / micrec=.
#ifndef XB_MIC_H
#define XB_MIC_H

#include "../../core/common/hds_types.h"

// sources (the user's choice)
enum { XB_MIC_OFF, XB_MIC_KINECT, XB_MIC_HEADSET, XB_MIC_USB, XB_MIC_AUTO, XB_MIC_SOURCES };
// backends (what captures)
enum { XB_MIC_B_NONE, XB_MIC_B_NUI, XB_MIC_B_XHV, XB_MIC_B_XMIC, XB_MIC_BACKENDS };
// states
enum
{
    XB_MIC_ST_OFF,       // source off
    XB_MIC_ST_ABSENT,    // no device for the source
    XB_MIC_ST_WAIT,      // a device found, not ready yet (Kinect starting: up to 7 s)
    XB_MIC_ST_READY,     // capturing
    XB_MIC_ST_ERROR,     // the API failed (XbMicStatus.hr); retried every few seconds
    XB_MIC_ST_PROFILE,   // headset: XHV2 refused every controller port (sign in a profile)
    XB_MIC_ST_UNSUPPORTED   // this system refuses the microphone module (dashboard without the Kinect's functions)
};

#define XB_MIC_RATE 16000

struct XbMicConfig
{
    int source;      // XB_MIC_* (default XB_MIC_OFF)
    int gainDb;      // -12 .. +36 (default 0)
    int gate;        // noise gate 0 off, 1 low (default), 2 medium, 3 high
    int talk;        // 0 always on (default), 1 only while the Talk control is held
    int blow;        // 1 (default): sustained breath detected (xb_mic_blowing), hds_blow.h
    int pipeline;    // Kinect: 0 chat (default), 1 speech
    int cpu;         // hardware thread of the capture threads (default 5)
    int xhvKinect;   // 1: the Kinect through XHV2's shared mic instead of NuiAudio (default 0)
    int xhvMode;     // 1: XHV2 voice chat mode started for the local talkers (default 1)
};

struct XbMicStatus
{
    int source, backend, state;
    int port;        // XHV2 / XMic controller port in use (-1)
    int peak;        // processed level, 0..32767, decaying (the level meter)
    long hr;         // last failing HRESULT / error code (0: none)
    u32 blocks;      // capture callbacks / transfers so far
    u32 samples;     // samples captured so far
    u32 dropped;     // samples lost because the ring was full
    u32 clipped;     // processed samples saturated
    u32 blows;       // blows detected so far
};

void xb_mic_config_default(XbMicConfig *c);
int  xb_mic_init(void);
int  xb_mic_dashboard(void);                   // the running dashboard's number (17559)
void xb_mic_module_path(const char *path);     // tests (ini micmodule=): this module file instead of the embedded one
void xb_mic_configure(const XbMicConfig *c);   // starts / stops / switches what captures
void xb_mic_frame(int talkHeld);               // main thread, once a frame: device polling (1 Hz), talk control
u32  xb_mic_read(s16 *out, u32 max);           // processed 16 kHz samples since the last call (the newest `max`)
int  xb_mic_blowing(void);                     // 1 while a blow is heard (blow detection on, talk control open)
void xb_mic_flush(void);                       // drops what was captured (paused, menu, game not listening)
void xb_mic_status(XbMicStatus *out);
void xb_mic_suspend(void);                     // every backend stopped (around xb_audio_shutdown / xb_audio_init)
void xb_mic_resume(void);
void xb_mic_shutdown(void);
const char *xb_mic_source_name(int source);    // "off", "kinect", "headset", "usb", "auto" (ini / settings values)
int  xb_mic_source_from_name(const char *s);   // -1 when unknown
const char *xb_mic_backend_name(int backend);
const char *xb_mic_state_name(int state);

// Diagnostics. ini mictest=SECONDS: every backend tried in turn (log lines "[mictest] ...", each API's result and
// time, the device ports, callbacks, level), raw capture written to game:\logs\mic_<backend>.wav; force = 1 also calls
// NuiAudioCreate when no Kinect is reported. ini micrec=SECONDS: the processed stream of a game run written to
// game:\logs\mic_capture.wav (xb_mic_record_stop at the end of the game, or when full).
void xb_mic_test(int seconds, int force);
void xb_mic_record_start(int seconds);
void xb_mic_record_stop(void);

#endif
