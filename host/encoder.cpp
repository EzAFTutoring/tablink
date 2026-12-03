#include "encoder.h"
#include <codecapi.h>
#include <mferror.h>
#include <wmcodecdsp.h>

// IID_ICodecAPI (not exported by every mingw import library)
static const GUID kIID_ICodecAPI = {0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};

static void set_codec_u32(ICodecAPI* c, const GUID& key, ULONG v) {
    if (!c) return;
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = v;
    c->SetValue(&key, &var);
}

static void set_codec_bool(ICodecAPI* c, const GUID& key, bool v) {
    if (!c) return;
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_BOOL;
    var.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
    c->SetValue(&key, &var);
}

Encoder::~Encoder() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }
    safe_release(codec_);
    safe_release(events_);
    safe_release(mft_);
}

bool Encoder::init(int w, int h, int fps, int bitrate_bps, bool prefer_hw, Output out) {
    w_ = w; h_ = h; fps_ = fps; bitrate_ = bitrate_bps; out_ = std::move(out);

    MFT_REGISTER_TYPE_INFO in_t{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO out_t{MFMediaType_Video, MFVideoFormat_H264};

    if (prefer_hw) {
        IMFActivate** acts = nullptr;
        UINT32 n = 0;
        if (SUCCEEDED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                                &in_t, &out_t, &acts, &n))) {
            bool ok = false;
            for (UINT32 i = 0; i < n; ++i) {
                if (!ok && try_create(acts[i])) ok = true;
                acts[i]->Release();
            }
            CoTaskMemFree(acts);
            if (ok) return true;
        }
        logf("No working hardware encoder found, using the software encoder");
    }

    // Microsoft's built-in software H.264 encoder (present on every Windows 10/11 install).
    HRESULT hr = CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_));
    if (FAILED(hr)) { logf("Could not create the H.264 encoder (0x%08lx)", hr); return false; }
    name_ = "Microsoft software H.264";
    async_ = false;
    if (!configure()) { safe_release(mft_); return false; }
    return true;
}

bool Encoder::try_create(IMFActivate* act) {
    WCHAR* fname = nullptr;
    UINT32 len = 0;
    std::string n = "hardware encoder";
    if (SUCCEEDED(act->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &fname, &len))) {
        char buf[256];
        WideCharToMultiByte(CP_UTF8, 0, fname, -1, buf, sizeof(buf), nullptr, nullptr);
        n = buf;
        CoTaskMemFree(fname);
    }
    if (FAILED(act->ActivateObject(IID_PPV_ARGS(&mft_)))) return false;
    IMFAttributes* attrs = nullptr;
    async_ = false;
    if (SUCCEEDED(mft_->GetAttributes(&attrs))) {
        UINT32 is_async = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &is_async)) && is_async) {
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            async_ = true;
        }
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        attrs->Release();
    }
    name_ = n;
    if (configure()) return true;
    logf("Hardware encoder \"%s\" refused the settings, skipping it", n.c_str());
    safe_release(codec_);
    safe_release(events_);
    safe_release(mft_);
    return false;
}

bool Encoder::configure() {
    HRESULT hr;
    mft_->QueryInterface(kIID_ICodecAPI, (void**)&codec_);
    if (codec_) {
        // Must be set before the media types for some encoders.
        set_codec_bool(codec_, CODECAPI_AVLowLatencyMode, true);
        set_codec_u32(codec_, CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
        set_codec_u32(codec_, CODECAPI_AVEncCommonMeanBitRate, (ULONG)bitrate_);
        set_codec_u32(codec_, CODECAPI_AVEncMPVGOPSize, (ULONG)(fps_ * 4));
        set_codec_u32(codec_, CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        set_codec_u32(codec_, CODECAPI_AVEncCommonQualityVsSpeed, 0);  // favour speed
    }

    IMFMediaType* ot = nullptr;
    MFCreateMediaType(&ot);
    ot->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    ot->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    ot->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)bitrate_);
    MFSetAttributeSize(ot, MF_MT_FRAME_SIZE, w_, h_);
    MFSetAttributeRatio(ot, MF_MT_FRAME_RATE, fps_, 1);
    MFSetAttributeRatio(ot, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    ot->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    ot->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    ot->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    ot->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    ot->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    ot->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    hr = mft_->SetOutputType(0, ot, 0);
    ot->Release();
    if (FAILED(hr)) { logf("Encoder rejected output format (0x%08lx)", hr); return false; }

    IMFMediaType* it = nullptr;
    MFCreateMediaType(&it);
    it->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    it->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(it, MF_MT_FRAME_SIZE, w_, h_);
    MFSetAttributeRatio(it, MF_MT_FRAME_RATE, fps_, 1);
    MFSetAttributeRatio(it, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    it->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    hr = mft_->SetInputType(0, it, 0);
    it->Release();
    if (FAILED(hr)) { logf("Encoder rejected input format (0x%08lx)", hr); return false; }

    MFT_OUTPUT_STREAM_INFO osi{};
    mft_->GetOutputStreamInfo(0, &osi);
    provides_samples_ = (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    out_size_ = osi.cbSize ? osi.cbSize : (DWORD)(w_ * h_ * 2);

    if (async_ && FAILED(mft_->QueryInterface(IID_PPV_ARGS(&events_)))) return false;
    if (FAILED(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0))) return false;
    if (FAILED(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) return false;
    return true;
}

// Pulls every finished frame out of the encoder and hands it to out_.
bool Encoder::drain_output() {
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob{};
        IMFSample* sample = nullptr;
        if (!provides_samples_) {
            IMFMediaBuffer* buf = nullptr;
            MFCreateSample(&sample);
            MFCreateMemoryBuffer(out_size_, &buf);
            sample->AddBuffer(buf);
            buf->Release();
            ob.pSample = sample;
        }
        DWORD status = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            safe_release(sample);
            return true;
        }
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            safe_release(sample);
            IMFMediaType* t = nullptr;
            if (SUCCEEDED(mft_->GetOutputAvailableType(0, 0, &t))) {
                mft_->SetOutputType(0, t, 0);
                t->Release();
            }
            continue;
        }
        if (FAILED(hr)) {
            safe_release(sample);
            logf("Encoder output error (0x%08lx)", hr);
            return false;
        }
        IMFSample* got = ob.pSample;
        if (got) {
            IMFMediaBuffer* cb = nullptr;
            if (SUCCEEDED(got->ConvertToContiguousBuffer(&cb))) {
                BYTE* p = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(cb->Lock(&p, nullptr, &len))) {
                    UINT32 clean = 0;
                    got->GetUINT32(MFSampleExtension_CleanPoint, &clean);
                    LONGLONG t = 0;
                    got->GetSampleTime(&t);
                    out_(p, len, clean != 0, (int64_t)(t / 10));
                    cb->Unlock();
                }
                cb->Release();
            }
            if (got != sample) got->Release();
        }
        safe_release(sample);
        if (async_) return true;  // async encoders announce each output with an event
    }
}

// Handles queued async-encoder events. Returns false on a fatal error.
bool Encoder::pump_async_events(bool wait_for_input) {
    for (;;) {
        if (wait_for_input && pending_input_ > 0) return true;
        IMFMediaEvent* ev = nullptr;
        HRESULT hr = events_->GetEvent(wait_for_input ? 0 : MF_EVENT_FLAG_NO_WAIT, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) return true;
        if (FAILED(hr)) return false;
        MediaEventType type = MEUnknown;
        ev->GetType(&type);
        ev->Release();
        if (type == METransformNeedInput) ++pending_input_;
        else if (type == METransformHaveOutput) { if (!drain_output()) return false; }
        if (!wait_for_input && type != METransformHaveOutput && type != METransformNeedInput) continue;
    }
}

bool Encoder::encode(const std::vector<uint8_t>& nv12, int64_t ts_us, bool force_key) {
    if (!mft_) return false;
    if (force_key) set_codec_u32(codec_, CODECAPI_AVEncVideoForceKeyFrame, 1);

    IMFMediaBuffer* buf = nullptr;
    if (FAILED(MFCreateMemoryBuffer((DWORD)nv12.size(), &buf))) return false;
    BYTE* p = nullptr;
    buf->Lock(&p, nullptr, nullptr);
    memcpy(p, nv12.data(), nv12.size());
    buf->Unlock();
    buf->SetCurrentLength((DWORD)nv12.size());
    IMFSample* s = nullptr;
    MFCreateSample(&s);
    s->AddBuffer(buf);
    buf->Release();
    s->SetSampleTime(ts_us * 10);
    s->SetSampleDuration(10000000LL / fps_);

    bool ok = true;
    if (async_) {
        ok = pump_async_events(true);
        if (ok) {
            HRESULT hr = mft_->ProcessInput(0, s, 0);
            --pending_input_;
            if (FAILED(hr)) ok = false;
        }
        if (ok) ok = pump_async_events(false);
    } else {
        HRESULT hr = mft_->ProcessInput(0, s, 0);
        if (hr == MF_E_NOTACCEPTING) { drain_output(); hr = mft_->ProcessInput(0, s, 0); }
        ok = SUCCEEDED(hr) && drain_output();
    }
    s->Release();
    return ok;
}
