// TabLink host: screen capture (DXGI Desktop Duplication) and BGRA -> NV12 conversion.
#pragma once
#include "util.h"
#include <d3d11.h>
#include <dxgi1_2.h>

struct MonitorInfo {
    int index = 0;
    IDXGIAdapter1* adapter = nullptr;   // owned by caller via release_monitors()
    IDXGIOutput1* output = nullptr;
    RECT rect{};                       // desktop coordinates (physical pixels)
    std::wstring device_name;
    std::wstring adapter_name;
    bool primary = false;
};

std::vector<MonitorInfo> list_monitors();
void release_monitors(std::vector<MonitorInfo>& v);

struct CursorState {
    bool updated = false;
    bool visible = false;
    int x = 0, y = 0;  // relative to the captured monitor
};

class Capture {
public:
    ~Capture();
    // out_w/out_h: encoded size (scaling happens on the GPU).
    bool init(const MonitorInfo& m, int out_w, int out_h);
    // Waits up to timeout_ms for a new screen image. Returns 1 if a new image was
    // copied, 0 if nothing changed, -1 if capture must be restarted.
    int next_frame(int timeout_ms, CursorState& cursor);
    // Converts the latest image to NV12 into `nv12` (size out_w*out_h*3/2).
    bool read_nv12(std::vector<uint8_t>& nv12);
    int src_w() const { return src_w_; }
    int src_h() const { return src_h_; }
    int out_w() const { return out_w_; }
    int out_h() const { return out_h_; }

private:
    bool init_gpu_convert();
    bool start_duplication();
    bool cpu_convert(std::vector<uint8_t>& nv12);

    IDXGIOutput1* output_ = nullptr;
    ID3D11Device* dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    IDXGIOutputDuplication* dup_ = nullptr;
    ID3D11Texture2D* bgra_ = nullptr;        // copy of the latest desktop image
    ID3D11Texture2D* bgra_staging_ = nullptr;
    ID3D11Texture2D* nv12_ = nullptr;
    ID3D11Texture2D* nv12_staging_ = nullptr;
    ID3D11VideoDevice* vdev_ = nullptr;
    ID3D11VideoContext* vctx_ = nullptr;
    ID3D11VideoProcessorEnumerator* venum_ = nullptr;
    ID3D11VideoProcessor* vp_ = nullptr;
    ID3D11VideoProcessorInputView* vin_ = nullptr;
    ID3D11VideoProcessorOutputView* vout_ = nullptr;
    bool gpu_convert_ = false;
    bool have_image_ = false;
    int src_w_ = 0, src_h_ = 0, out_w_ = 0, out_h_ = 0;
};
