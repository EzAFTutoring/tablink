// TabLink host: H.264 encoding through Windows Media Foundation, tuned for low latency.
#pragma once
#include "util.h"
#include <functional>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>

class Encoder {
public:
    // data is Annex B H.264 (start codes, SPS/PPS before each keyframe)
    using Output = std::function<void(const uint8_t* data, size_t len, bool key, int64_t ts_us)>;

    ~Encoder();
    bool init(int w, int h, int fps, int bitrate_bps, bool prefer_hw, Output out);
    bool encode(const std::vector<uint8_t>& nv12, int64_t ts_us, bool force_key);
    const char* name() const { return name_.c_str(); }

private:
    bool try_create(IMFActivate* act);
    bool configure();
    bool drain_output();
    bool pump_async_events(bool wait_for_input);
    void emit(const uint8_t* p, size_t n, bool clean, int64_t ts);
    void load_sequence_header();
    std::vector<uint8_t> seq_header_, conv_, withhdr_;
    int debug_left_ = 4;

    IMFTransform* mft_ = nullptr;
    IMFMediaEventGenerator* events_ = nullptr;
    ICodecAPI* codec_ = nullptr;
    bool async_ = false;
    int pending_input_ = 0;
    bool provides_samples_ = false;
    DWORD out_size_ = 0;
    int w_ = 0, h_ = 0, fps_ = 60, bitrate_ = 0;
    Output out_;
    std::string name_;
};
