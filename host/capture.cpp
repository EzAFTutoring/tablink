#include "capture.h"
#include <cstring>

std::vector<MonitorInfo> list_monitors() {
    std::vector<MonitorInfo> out;
    IDXGIFactory1* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return out;
    IDXGIAdapter1* a = nullptr;
    for (UINT ai = 0; f->EnumAdapters1(ai, &a) != DXGI_ERROR_NOT_FOUND; ++ai) {
        DXGI_ADAPTER_DESC1 ad{};
        a->GetDesc1(&ad);
        IDXGIOutput* o = nullptr;
        for (UINT oi = 0; a->EnumOutputs(oi, &o) != DXGI_ERROR_NOT_FOUND; ++oi) {
            DXGI_OUTPUT_DESC od{};
            o->GetDesc(&od);
            IDXGIOutput1* o1 = nullptr;
            if (od.AttachedToDesktop && SUCCEEDED(o->QueryInterface(__uuidof(IDXGIOutput1), (void**)&o1))) {
                MonitorInfo m;
                m.index = (int)out.size();
                m.adapter = a;
                a->AddRef();
                m.output = o1;
                m.rect = od.DesktopCoordinates;
                m.device_name = od.DeviceName;
                m.adapter_name = ad.Description;
                m.primary = (od.DesktopCoordinates.left == 0 && od.DesktopCoordinates.top == 0);
                out.push_back(m);
            }
            o->Release();
        }
        a->Release();
    }
    f->Release();
    return out;
}

void release_monitors(std::vector<MonitorInfo>& v) {
    for (auto& m : v) { safe_release(m.output); safe_release(m.adapter); }
    v.clear();
}

Capture::~Capture() {
    safe_release(vout_); safe_release(vin_); safe_release(vp_); safe_release(venum_);
    safe_release(vctx_); safe_release(vdev_);
    safe_release(nv12_staging_); safe_release(nv12_); safe_release(bgra_staging_); safe_release(bgra_);
    safe_release(dup_); safe_release(ctx_); safe_release(dev_); safe_release(output_);
}

bool Capture::init(const MonitorInfo& m, int out_w, int out_h) {
    output_ = m.output;
    output_->AddRef();
    src_w_ = m.rect.right - m.rect.left;
    src_h_ = m.rect.bottom - m.rect.top;
    out_w_ = out_w;
    out_h_ = out_h;

    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
    HRESULT hr = D3D11CreateDevice(m.adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                   levels, 3, D3D11_SDK_VERSION, &dev_, nullptr, &ctx_);
    if (FAILED(hr))
        hr = D3D11CreateDevice(m.adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels, 3, D3D11_SDK_VERSION, &dev_,
                               nullptr, &ctx_);
    if (FAILED(hr)) { logf("Could not create a Direct3D device (0x%08lx)", hr); return false; }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = src_w_; td.Height = src_h_; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &bgra_))) return false;

    gpu_convert_ = init_gpu_convert();
    if (!gpu_convert_) {
        logf("GPU colour conversion unavailable; using the slower CPU path");
        if (out_w_ != src_w_ || out_h_ != src_h_) {
            logf("CPU path cannot scale, streaming at native %dx%d", src_w_, src_h_);
            out_w_ = src_w_ & ~1; out_h_ = src_h_ & ~1;
        }
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &bgra_staging_))) return false;
    }
    return start_duplication();
}

bool Capture::init_gpu_convert() {
    if (FAILED(dev_->QueryInterface(__uuidof(ID3D11VideoDevice), (void**)&vdev_))) return false;
    if (FAILED(ctx_->QueryInterface(__uuidof(ID3D11VideoContext), (void**)&vctx_))) return false;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = {60, 1}; cd.OutputFrameRate = {60, 1};
    cd.InputWidth = src_w_; cd.InputHeight = src_h_;
    cd.OutputWidth = out_w_; cd.OutputHeight = out_h_;
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    if (FAILED(vdev_->CreateVideoProcessorEnumerator(&cd, &venum_))) return false;
    UINT flags = 0;
    if (FAILED(venum_->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &flags)) ||
        !(flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT))
        return false;
    if (FAILED(vdev_->CreateVideoProcessor(venum_, 0, &vp_))) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = out_w_; td.Height = out_h_; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &nv12_))) return false;
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &nv12_staging_))) return false;

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (FAILED(vdev_->CreateVideoProcessorInputView(bgra_, venum_, &ivd, &vin_))) return false;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(vdev_->CreateVideoProcessorOutputView(nv12_, venum_, &ovd, &vout_))) return false;

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in_cs{};   // full-range RGB
    in_cs.RGB_Range = 0;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE out_cs{};  // BT.709, limited range (what browsers expect)
    out_cs.YCbCr_Matrix = 1;
    out_cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    vctx_->VideoProcessorSetStreamColorSpace(vp_, 0, &in_cs);
    vctx_->VideoProcessorSetOutputColorSpace(vp_, &out_cs);
    RECT src{0, 0, src_w_, src_h_}, dst{0, 0, out_w_, out_h_};
    vctx_->VideoProcessorSetStreamSourceRect(vp_, 0, TRUE, &src);
    vctx_->VideoProcessorSetStreamDestRect(vp_, 0, TRUE, &dst);
    vctx_->VideoProcessorSetOutputTargetRect(vp_, TRUE, &dst);
    vctx_->VideoProcessorSetStreamFrameFormat(vp_, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    return true;
}

bool Capture::start_duplication() {
    safe_release(dup_);
    for (int attempt = 0; attempt < 50; ++attempt) {
        HRESULT hr = output_->DuplicateOutput(dev_, &dup_);
        if (SUCCEEDED(hr)) return true;
        if (hr == E_ACCESSDENIED || hr == DXGI_ERROR_SESSION_DISCONNECTED || hr == DXGI_ERROR_UNSUPPORTED) {
            Sleep(200);  // e.g. lock screen or UAC prompt is showing
            continue;
        }
        logf("Screen capture failed to start (0x%08lx)", hr);
        return false;
    }
    logf("Screen capture is blocked (lock screen or admin prompt?)");
    return false;
}

int Capture::next_frame(int timeout_ms, CursorState& cursor) {
    if (!dup_ && !start_duplication()) { Sleep(500); return -1; }
    DXGI_OUTDUPL_FRAME_INFO fi{};
    IDXGIResource* res = nullptr;
    HRESULT hr = dup_->AcquireNextFrame((UINT)timeout_ms, &fi, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return 0;
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        safe_release(dup_);
        return -1;
    }
    if (FAILED(hr)) { safe_release(dup_); return -1; }

    if (fi.LastMouseUpdateTime.QuadPart != 0) {
        cursor.updated = true;
        cursor.visible = fi.PointerPosition.Visible;
        cursor.x = fi.PointerPosition.Position.x;
        cursor.y = fi.PointerPosition.Position.y;
    }
    int result = 0;
    if (fi.LastPresentTime.QuadPart != 0 || !have_image_) {
        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex))) {
            ctx_->CopyResource(bgra_, tex);
            tex->Release();
            have_image_ = true;
            result = 1;
        }
    }
    res->Release();
    dup_->ReleaseFrame();
    return result;
}

bool Capture::read_nv12(std::vector<uint8_t>& nv12) {
    if (!have_image_) return false;
    nv12.resize((size_t)out_w_ * out_h_ * 3 / 2);
    if (!gpu_convert_) return cpu_convert(nv12);

    D3D11_VIDEO_PROCESSOR_STREAM st{};
    st.Enable = TRUE;
    st.pInputSurface = vin_;
    if (FAILED(vctx_->VideoProcessorBlt(vp_, vout_, 0, 1, &st))) return false;
    ctx_->CopyResource(nv12_staging_, nv12_);
    D3D11_MAPPED_SUBRESOURCE mp{};
    if (FAILED(ctx_->Map(nv12_staging_, 0, D3D11_MAP_READ, 0, &mp))) return false;
    const uint8_t* srcp = (const uint8_t*)mp.pData;
    uint8_t* dst = nv12.data();
    for (int y = 0; y < out_h_; ++y) memcpy(dst + (size_t)y * out_w_, srcp + (size_t)y * mp.RowPitch, out_w_);
    const uint8_t* uv = srcp + (size_t)mp.RowPitch * out_h_;
    uint8_t* duv = dst + (size_t)out_w_ * out_h_;
    for (int y = 0; y < out_h_ / 2; ++y) memcpy(duv + (size_t)y * out_w_, uv + (size_t)y * mp.RowPitch, out_w_);
    ctx_->Unmap(nv12_staging_, 0);
    return true;
}

// Fallback: BGRA -> NV12 (BT.709 limited range) on the CPU.
bool Capture::cpu_convert(std::vector<uint8_t>& nv12) {
    ctx_->CopyResource(bgra_staging_, bgra_);
    D3D11_MAPPED_SUBRESOURCE mp{};
    if (FAILED(ctx_->Map(bgra_staging_, 0, D3D11_MAP_READ, 0, &mp))) return false;
    const int w = out_w_, h = out_h_;
    uint8_t* Y = nv12.data();
    uint8_t* UV = Y + (size_t)w * h;
    for (int y = 0; y < h; y += 2) {
        const uint8_t* r0 = (const uint8_t*)mp.pData + (size_t)y * mp.RowPitch;
        const uint8_t* r1 = r0 + mp.RowPitch;
        for (int x = 0; x < w; x += 2) {
            int sr = 0, sg = 0, sb = 0;
            for (int k = 0; k < 4; ++k) {
                const uint8_t* p = (k < 2 ? r0 : r1) + (x + (k & 1)) * 4;
                int b = p[0], g = p[1], r = p[2];
                Y[(size_t)(y + (k >> 1)) * w + x + (k & 1)] = (uint8_t)((47 * r + 157 * g + 16 * b + 4096 + 128) >> 8);
                sr += r; sg += g; sb += b;
            }
            sr >>= 2; sg >>= 2; sb >>= 2;
            uint8_t* uv = UV + (size_t)(y / 2) * w + x;
            uv[0] = (uint8_t)((-26 * sr - 87 * sg + 112 * sb + 32768 + 128) >> 8);
            uv[1] = (uint8_t)((112 * sr - 102 * sg - 10 * sb + 32768 + 128) >> 8);
        }
    }
    ctx_->Unmap(bgra_staging_, 0);
    return true;
}
