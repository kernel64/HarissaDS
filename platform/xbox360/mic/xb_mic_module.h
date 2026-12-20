// HarissaDS - the microphone module (harissads_mic.xex, built by mic\harissads_mic.vcxproj).
//
// The XDK's capture libraries (NuiAudio, XHV2, XMic) import system functions that dashboards from before the
// Kinect do not have, and a program with one missing import does not start at all. They are therefore linked
// only into this small DLL. It travels inside default.xex (section "hdsmic"), is written next to it and loaded
// the first time a microphone source is used: where the system refuses it, the emulator goes on without a
// microphone. The module only hands out the libraries' entry points; all the logic is in xb_mic.cpp.
//
// One exception: XHV2 gets an XAudio2 engine created HERE (xhvCreate / xhvRelease), never the program's. The module
// and the program each link their own copy of the XDK's run-time library, so each has its own heap; XHV2 (in the
// module) frees XAudio2 objects it was handed, and with the program's engine that free went to the wrong heap
// (a crash in RtlpInsertFreeBlock once a headset talked, found in HarissaDC).
#ifndef XB_MIC_MODULE_H
#define XB_MIC_MODULE_H

#define XB_MIC_MODULE_VERSION 3
#define XB_MIC_MODULE_ORDINAL 1   // const XbMicApi *xb_mic_module_api(void)

struct XbMicApi
{
    DWORD size, version;   // sizeof(XbMicApi), XB_MIC_MODULE_VERSION
    decltype(&XNuiGetHardwareStatus) nuiHardwareStatus;
    decltype(&NuiAudioCreate) nuiCreate;
    decltype(&NuiAudioRegisterCallbacks) nuiRegister;
    decltype(&NuiAudioUnregisterCallbacks) nuiUnregister;
    decltype(&NuiAudioRelease) nuiRelease;
    decltype(&NuiAudioIsCalibrationValid) nuiCalibrationValid;
    // XHV2CreateEngine on the module's own XAudio2 engine + mastering voice (made at the first call; p->pXAudio2
    // is filled in). xhvRelease(engine or NULL) releases the XHV2 engine, then that XAudio2 engine: also call it
    // with NULL after a failed xhvCreate.
    HRESULT (*xhvCreate)(XHV_INIT_PARAMS *p, HANDLE *worker, IXHV2Engine **engine);
    void (*xhvRelease)(IXHV2Engine *engine);
    void *xhvVoiceChat;   // XHV_VOICECHAT_MODE
    decltype(&XMicGetStatus) micStatus;
    decltype(&XMicGetCapabilities) micCapabilities;
    decltype(&XMicGetGain) micGetGain;
    decltype(&XMicSetGain) micSetGain;
    decltype(&XMicStart) micStart;
    decltype(&XMicStop) micStop;
    decltype(&XMicRequestData) micRequest;
};

typedef const XbMicApi *(*XbMicModuleApi)(void);

#endif
