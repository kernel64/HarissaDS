// HarissaDS - the microphone module: entry points of NuiAudio, XHV2 and XMic (xb_mic_module.h).
#include <xtl.h>
#include <xinput2.h>
#include <xaudio2.h>
#include <xhv2.h>
#include <xmic.h>
#include <NuiAudio.h>

#include "xb_mic_module.h"

BOOL APIENTRY DllMain(HANDLE, DWORD, LPVOID) { return TRUE; }

// XHV2's XAudio2 engine: the module's own (xb_mic_module.h says why), alive only while XHV2 is
static IXAudio2 *s_xa;
static IXAudio2MasteringVoice *s_master;

static void xa_release(void)
{
    if (s_master) s_master->DestroyVoice();
    if (s_xa) s_xa->Release();
    s_master = 0;
    s_xa = 0;
}

static HRESULT xhv_create(XHV_INIT_PARAMS *p, HANDLE *worker, IXHV2Engine **engine)
{
    HRESULT hr;
    if (!s_xa)
    {
        hr = XAudio2Create(&s_xa, 0, XboxThread5);
        if (FAILED(hr))
        {
            s_xa = 0;
            return hr;
        }
        hr = s_xa->CreateMasteringVoice(&s_master);
        if (FAILED(hr))
        {
            s_master = 0;
            xa_release();
            return hr;
        }
    }
    p->pXAudio2 = s_xa;
    return XHV2CreateEngine(p, worker, engine);
}

static void xhv_release(IXHV2Engine *engine)
{
    if (engine) engine->Release();
    xa_release();
}

extern "C" const XbMicApi *xb_mic_module_api(void)
{
    static XbMicApi a;
    a.size = sizeof(a);
    a.version = XB_MIC_MODULE_VERSION;
    a.nuiHardwareStatus = XNuiGetHardwareStatus;
    a.nuiCreate = NuiAudioCreate;
    a.nuiRegister = NuiAudioRegisterCallbacks;
    a.nuiUnregister = NuiAudioUnregisterCallbacks;
    a.nuiRelease = NuiAudioRelease;
    a.nuiCalibrationValid = NuiAudioIsCalibrationValid;
    a.xhvCreate = xhv_create;
    a.xhvRelease = xhv_release;
    a.xhvVoiceChat = (void *)XHV_VOICECHAT_MODE;
    a.micStatus = XMicGetStatus;
    a.micCapabilities = XMicGetCapabilities;
    a.micGetGain = XMicGetGain;
    a.micSetGain = XMicSetGain;
    a.micStart = XMicStart;
    a.micStop = XMicStop;
    a.micRequest = XMicRequestData;
    return &a;
}
