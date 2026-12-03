// TabLink host: streams a Windows monitor to a tablet browser and injects pen/touch input back.
#include "capture.h"
#include "encoder.h"
#include "input.h"
#include "page.h"
#include "server.h"
#include <atomic>
#include <cstdlib>
#include <cwchar>
#include <memory>
#include <mfapi.h>

struct Options {
    int port = 47600;
    int monitor = -1;   // -1 = pick automatically
    int fps = 60;
    double mbps = 15.0;
    int height = 0;     // 0 = native
    bool hw = true;
    bool input = true;
    bool adb = true;
    bool list = false;
};

static void usage() {
    std::printf(
        "TabLink host - use a tablet as a second screen with pen input\n\n"
        "  tablink.exe [options]\n\n"
        "  --list            show monitors and exit\n"
        "  --monitor N       stream monitor N (default: the virtual/secondary monitor)\n"
        "  --fps N           frame rate cap (default 60)\n"
        "  --bitrate MBPS    video bitrate in megabits/s (default 15)\n"
        "  --height N        scale the stream to N pixels tall (default: native)\n"
        "  --software        use the software encoder only\n"
        "  --port N          network port (default 47600)\n"
        "  --no-input        view only, ignore pen/touch from the tablet\n"
        "  --no-adb          do not run 'adb reverse' for USB\n");
}

static bool parse_args(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&](double& v) { if (i + 1 >= argc) return false; v = atof(argv[++i]); return true; };
        double v = 0;
        if (a == "--list") o.list = true;
        else if (a == "--monitor" && next(v)) o.monitor = (int)v;
        else if (a == "--fps" && next(v)) o.fps = std::max(5, std::min(144, (int)v));
        else if (a == "--bitrate" && next(v)) o.mbps = std::max(1.0, std::min(200.0, v));
        else if (a == "--height" && next(v)) o.height = (int)v;
        else if (a == "--port" && next(v)) o.port = (int)v;
        else if (a == "--software") o.hw = false;
        else if (a == "--no-input") o.input = false;
        else if (a == "--no-adb") o.adb = false;
        else { usage(); return false; }
    }
    return true;
}

static std::string narrow(const std::wstring& w) {
    char buf[512];
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, buf, sizeof(buf), nullptr, nullptr);
    return buf;
}

// ------------------------------------------------------------ adb reverse (USB)

static std::wstring find_adb() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring dir(path);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    std::wstring candidates[] = {dir + L"adb.exe", dir + L"platform-tools\\adb.exe"};
    for (auto& c : candidates)
        if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) return c;
    wchar_t found[MAX_PATH];
    if (SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, found, nullptr)) return found;
    wchar_t local[MAX_PATH];
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) {
        std::wstring p = std::wstring(local) + L"\\Android\\Sdk\\platform-tools\\adb.exe";
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    }
    return L"";
}

static DWORD run_hidden(const std::wstring& cmdline, DWORD timeout_ms) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = cmdline;
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return (DWORD)-1;
    DWORD code = (DWORD)-1;
    if (WaitForSingleObject(pi.hProcess, timeout_ms) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

static void adb_loop(int port) {
    std::wstring adb = find_adb();
    if (adb.empty()) {
        logf("USB: adb.exe not found. Put Android platform-tools next to tablink.exe or on PATH to use USB.");
        return;
    }
    logf("USB: using %s", narrow(adb).c_str());
    std::wstring cmd = L"\"" + adb + L"\" reverse tcp:" + std::to_wstring(port) + L" tcp:" + std::to_wstring(port);
    int last = -2;
    for (;;) {
        DWORD code = run_hidden(cmd, 5000);
        int ok = code == 0 ? 1 : 0;
        if (ok != last) {
            if (ok) logf("USB: tablet linked. On the tablet open Chrome at  http://localhost:%d", port);
            else logf("USB: no tablet found yet (plug it in and allow USB debugging)");
            last = ok;
        }
        Sleep(3000);
    }
}

// ------------------------------------------------------------ helpers

// Builds the browser codec string (e.g. "avc1.4d0033") from the SPS in a keyframe.
static std::string codec_from_sps(const uint8_t* p, size_t n) {
    for (size_t i = 0; i + 7 < n; ++i) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 && (p[i + 3] & 0x1F) == 7) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "avc1.%02x%02x%02x", p[i + 4], p[i + 5], p[i + 6]);
            return buf;
        }
    }
    return "";
}

static void print_local_ips(int port) {
    char host[256];
    if (gethostname(host, sizeof(host)) != 0) return;
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    if (getaddrinfo(host, nullptr, &hints, &res) != 0) return;
    for (addrinfo* a = res; a; a = a->ai_next) {
        char ip[64];
        inet_ntop(AF_INET, &((sockaddr_in*)a->ai_addr)->sin_addr, ip, sizeof(ip));
        if (strncmp(ip, "127.", 4) != 0) logf("Wi-Fi: http://%s:%d", ip, port);
    }
    freeaddrinfo(res);
}

// ------------------------------------------------------------ main

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Options opt;
    if (!parse_args(argc, argv, opt)) return 1;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    auto monitors = list_monitors();
    if (monitors.empty()) { logf("No monitors found."); return 1; }
    std::printf("Monitors:\n");
    for (auto& m : monitors)
        std::printf("  %d: %dx%d at (%ld,%ld)  %s%s  [%s]\n", m.index, (int)(m.rect.right - m.rect.left),
                    (int)(m.rect.bottom - m.rect.top), m.rect.left, m.rect.top, narrow(m.device_name).c_str(),
                    m.primary ? "  (main)" : "", narrow(m.adapter_name).c_str());
    if (opt.list) return 0;

    int pick = opt.monitor;
    if (pick < 0) {
        pick = 0;
        for (auto& m : monitors)
            if (!m.primary) pick = m.index;  // prefer the extra (virtual) monitor
    }
    if (pick >= (int)monitors.size()) { logf("Monitor %d does not exist.", pick); return 1; }
    MonitorInfo& mon = monitors[pick];
    int src_w = mon.rect.right - mon.rect.left, src_h = mon.rect.bottom - mon.rect.top;
    if (mon.primary && monitors.size() == 1)
        logf("Only one monitor found: streaming your main screen (mirror). Install the virtual display driver to extend.");

    int out_h = opt.height > 0 && opt.height < src_h ? opt.height : src_h;
    int out_w = (int)((int64_t)src_w * out_h / src_h);
    out_w &= ~1; out_h &= ~1;

    Capture cap;
    if (!cap.init(mon, out_w, out_h)) { logf("Could not start screen capture."); return 1; }
    out_w = cap.out_w(); out_h = cap.out_h();

    Server server;
    Injector injector;
    if (opt.input) injector.init(mon.rect);

    std::atomic<bool> key_request{true};
    std::mutex config_mu;
    std::string config_json;

    server.on_connect = [&](Client& c) {
        std::lock_guard<std::mutex> lk(config_mu);
        if (!config_json.empty()) server.send_text(c, config_json);
        key_request = true;
    };
    server.on_text = [&](Client&, const std::string& s) {
        if (s.find("\"key\"") != std::string::npos) key_request = true;
    };
    std::mutex input_mu;
    server.on_binary = [&](Client&, const uint8_t* p, size_t n) {
        if (!opt.input) return;
        InputEvent e;
        // Several events may be packed into one message.
        for (size_t off = 0; off + 32 <= n; off += 32)
            if (parse_input(p + off, 32, e)) {
                std::lock_guard<std::mutex> lk(input_mu);
                injector.handle(e);
            }
    };

    if (!server.start(opt.port, TABLINK_PAGE)) return 1;

    std::atomic<int64_t> bytes_sent{0};
    std::atomic<int> frames_sent{0};
    Encoder::Output on_video = [&](const uint8_t* d, size_t n, bool key, int64_t ts) {
        if (!key) {  // some encoders don't tag keyframes; look for an IDR slice
            for (size_t i = 0; i + 3 < n && i < 256; ++i)
                if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1 && (d[i + 3] & 0x1F) == 5) { key = true; break; }
        }
        if (key) {
            std::string codec = codec_from_sps(d, n);
            if (!codec.empty()) {
                std::string js = "{\"t\":\"config\",\"codec\":\"" + codec + "\",\"w\":" + std::to_string(out_w) +
                                 ",\"h\":" + std::to_string(out_h) + "}";
                std::lock_guard<std::mutex> lk(config_mu);
                if (js != config_json) {
                    config_json = js;
                    WsMessage m;
                    m.binary = false;
                    m.data = make_payload(js.data(), js.size());
                    server.broadcast(m);
                }
            }
        }
        std::vector<uint8_t> msg(10 + n);
        msg[0] = 1;
        msg[1] = key ? 1 : 0;
        memcpy(&msg[2], &ts, 8);
        memcpy(&msg[10], d, n);
        WsMessage m;
        m.is_video = true;
        m.is_key = key;
        m.data = std::make_shared<std::vector<uint8_t>>(std::move(msg));
        server.broadcast(m);
        bytes_sent += (int64_t)n;
        ++frames_sent;
    };
    auto enc = std::make_unique<Encoder>();
    if (!enc->init(out_w, out_h, opt.fps, (int)(opt.mbps * 1e6), opt.hw, on_video)) {
        logf("Could not start the video encoder.");
        return 1;
    }
    bool using_hw = opt.hw && std::string(enc->name()).find("Microsoft software") == std::string::npos;
    int encode_failures = 0;

    std::printf("\n");
    logf("Streaming monitor %d (%dx%d) as %dx%d @ up to %d fps, %.0f Mbps, encoder: %s", pick, src_w, src_h, out_w,
         out_h, opt.fps, opt.mbps, enc->name());
    logf("Pen/touch input: %s", opt.input ? "on" : "off");
    print_local_ips(opt.port);
    if (opt.adb) std::thread([&] { adb_loop(opt.port); }).detach();
    else logf("USB: run  adb reverse tcp:%d tcp:%d  then open http://localhost:%d on the tablet", opt.port, opt.port, opt.port);

    // ------------------------------------------------------------ capture loop
    std::vector<uint8_t> nv12;
    const int64_t interval = 1000000 / opt.fps;
    int64_t last_encode = 0, last_stats = now_us(), encode_time_total = 0;
    bool dirty = false;
    CursorState cursor;
    int last_cx = -1, last_cy = -1;
    bool last_cv = false;

    for (;;) {
        int64_t t = now_us();
        int wait_ms = (int)std::max<int64_t>(1, (interval - (t - last_encode)) / 1000);
        int r = cap.next_frame(wait_ms, cursor);
        if (r < 0) { Sleep(10); dirty = true; continue; }
        if (r > 0) dirty = true;

        if (cursor.updated) {
            cursor.updated = false;
            if (cursor.x != last_cx || cursor.y != last_cy || cursor.visible != last_cv) {
                last_cx = cursor.x; last_cy = cursor.y; last_cv = cursor.visible;
                char js[128];
                std::snprintf(js, sizeof(js), "{\"t\":\"cursor\",\"x\":%.5f,\"y\":%.5f,\"v\":%d}",
                              (double)cursor.x / src_w, (double)cursor.y / src_h, cursor.visible ? 1 : 0);
                WsMessage m;
                m.binary = false;
                m.data = make_payload(js, strlen(js));
                server.broadcast(m);
            }
        }

        if (server.client_count() == 0) { dirty = true; continue; }
        t = now_us();
        bool want_key = key_request.exchange(false) || server.any_client_needs_key();
        // Re-send the picture once a second even when nothing moves, so a dropped frame heals.
        bool refresh = (t - last_encode) > 1000000;
        if ((dirty || want_key || refresh) && (t - last_encode) >= interval) {
            if (cap.read_nv12(nv12)) {
                int64_t e0 = now_us();
                bool enc_ok = enc->encode(nv12, t, want_key);
                encode_time_total += now_us() - e0;
                encode_failures = enc_ok ? 0 : encode_failures + 1;
                if (encode_failures >= 30) {
                    logf("Encoder \"%s\" keeps failing, restarting%s", enc->name(),
                         using_hw ? " with the software encoder" : "");
                    enc = std::make_unique<Encoder>();
                    if (!enc->init(out_w, out_h, opt.fps, (int)(opt.mbps * 1e6), false, on_video)) return 1;
                    using_hw = false;
                    encode_failures = 0;
                    key_request = true;
                }
                last_encode = t;
                dirty = false;
            }
        }

        if (t - last_stats > 5000000) {
            double secs = (t - last_stats) / 1e6;
            int f = frames_sent.exchange(0);
            int64_t b = bytes_sent.exchange(0);
            if (f > 0)
                logf("%.0f fps, %.1f Mbps, encode %.1f ms/frame", f / secs, b * 8 / secs / 1e6,
                     encode_time_total / 1000.0 / f);
            encode_time_total = 0;
            last_stats = t;
        }
    }
}
