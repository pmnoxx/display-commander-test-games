// dx11_game.exe: a small Direct3D 11 game for testing Display Commander. It behaves the way the options say, see README.md.
#include <windows.h>

#include <DirectXMath.h>
#include <d3d11_1.h>
#include <dxgi1_5.h>
#include <shellapi.h>
#include <timeapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "character.h"

// Made from scene.hlsl, see CMakeLists.txt.
#include "BalloonPS.h"
#include "BalloonShadowVS.h"
#include "BalloonVS.h"
#include "BoxPS.h"
#include "BoxShadowVS.h"
#include "BoxVS.h"
#include "FinalPS.h"
#include "GasPS.h"
#include "GasVS.h"
#include "LoadVS.h"
#include "OutlinePS.h"
#include "OutlineVS.h"
#include "PersonPS.h"
#include "PersonShadowVS.h"
#include "PersonVS.h"
#include "ScreenVS.h"
#include "TexturePS.h"

using Microsoft::WRL::ComPtr;

namespace {

// The clock of PresentMon's --qpc_time_ms.
double NowMs() {
    static const double frequency = [] {
        LARGE_INTEGER value;
        QueryPerformanceFrequency(&value);
        return static_cast<double>(value.QuadPart);
    }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * 1000.0 / frequency;
}

void Check(HRESULT hr, const char* what) {
    if (SUCCEEDED(hr)) return;
    char text[128];
    snprintf(text, sizeof(text), "%s failed: 0x%08lX", what, static_cast<unsigned long>(hr));
    throw std::runtime_error(text);
}

// False: `text` is no number from `low` to `high`.
template <typename T>
bool Number(const std::string& text, double low, double high, T* target) {
    char* end = nullptr;
    const double number = strtod(text.c_str(), &end);
    if (end == text.c_str() || *end != 0 || !(number >= low && number <= high)) return false;
    *target = static_cast<T>(number);
    return true;
}

std::filesystem::path Path(const std::string& utf8) { return std::u8string(utf8.begin(), utf8.end()); }

// Work per frame: "<ms>[,<kind>[,<amount>[,<period in frames>]]]"
struct Load {
    double ms = 0.0;
    std::string kind = "steady";
    double amount = 0.5;
    int period = 120;

    bool Parse(const std::string& text) {
        std::vector<std::string> parts(1);
        for (const char c : text) {
            if (c == ',') {
                parts.emplace_back();
            } else {
                parts.back() += c;
            }
        }
        Load load;
        if (parts.size() > 1) load.kind = parts[1];
        if (load.kind == "spike") load.amount = 5.0;
        const std::initializer_list<const char*> kinds = {"steady", "random", "alternate", "spike", "sine", "step"};
        if (std::find(kinds.begin(), kinds.end(), load.kind) == kinds.end() || parts.size() > 4 || !Number(parts[0], 0, 1000, &load.ms)
            || (parts.size() > 2 && !Number(parts[2], 0, 1000, &load.amount))
            || (parts.size() > 3 && !Number(parts[3], 1, 1000000, &load.period))) {
            return false;
        }
        *this = load;
        return true;
    }

    double At(uint64_t frame) const {
        const double phase = static_cast<double>(frame % period) / period;
        double factor = 1.0;
        if (kind == "random") factor += amount * (2.0 * rand() / RAND_MAX - 1.0);  // the same row of numbers every time
        if (kind == "alternate") factor += frame % 2 == 0 ? amount : -amount;
        if (kind == "spike" && frame % period == 0) factor = amount;
        if (kind == "sine") factor += amount * std::sin(2.0 * 3.14159265358979 * phase);
        if (kind == "step") factor += phase < 0.5 ? -amount : amount;
        return (std::max)(ms * factor, 0.0);
    }

    std::string Text() const {
        char text[64];
        snprintf(text, sizeof(text), kind == "steady" ? "%.1f ms" : "%.1f ms %s %.1f", ms, kind.c_str(), amount);
        return text;
    }
};

struct Settings {
    std::string window = "windowed";
    std::string swap = "flip_discard";
    std::string unfocused = "run";
    std::string focus = "messages";
    std::string mouse = "free";
    std::string log;
    std::string character;
    int width = 1280;
    int height = 720;
    int vsync = 1;
    int tearing = 1;
    int buffers = 3;
    int latency = 0;
    int waitable = 0;
    int background = 0;
    int hud = 1;
    int aniso = 16;
    int camera = 0;
    double scale = 2.0;
    double fps = 0.0;
    double seconds = 0.0;
    Load cpu;
    Load gpu;
} g;

HWND g_hwnd = nullptr;
bool g_quit = false;
bool g_rebuild = true;   // the window or the swapchain has to change
bool g_resized = false;
bool g_active = false;   // as the window messages say
double g_loading_until = 0.0;

// An option of the command line, a step of the timeline (--at) or a key. False: there is no such option or value.
bool Set(const std::string& name, const std::string& value) {
    const auto choice = [&](std::string* target, std::initializer_list<const char*> values) {
        if (std::find(values.begin(), values.end(), value) == values.end()) return false;
        *target = value;
        return true;
    };
    const auto number = [&](auto* target, double low, double high) { return Number(value, low, high, target); };
    if (name == "cpu") return g.cpu.Parse(value);
    if (name == "gpu") return g.gpu.Parse(value);
    if (name == "fps") return number(&g.fps, 0, 10000);
    if (name == "vsync") return number(&g.vsync, 0, 4);
    if (name == "hud") return number(&g.hud, 0, 1);
    if (name == "aniso") return number(&g.aniso, 1, 16);
    if (name == "camera") return number(&g.camera, 0, 64);
    if (name == "seconds") return number(&g.seconds, 0, 1000000);
    if (name == "unfocused") return choice(&g.unfocused, {"run", "pause", "minimize"});
    if (name == "focus") return choice(&g.focus, {"messages", "poll"});
    if (name == "mouse") return choice(&g.mouse, {"free", "lock"});
    if (name == "background") return number(&g.background, 0, 1);
    if (name == "log") return g.log = value, true;
    if (name == "character") return g.character = value, true;
    if (name == "loading") {
        double seconds = 0.0;
        if (!number(&seconds, 0, 1000)) return false;
        g_loading_until = NowMs() + seconds * 1000.0;
        return true;
    }
    g_rebuild = true;
    if (name == "window") return choice(&g.window, {"windowed", "borderless", "exclusive"});
    if (name == "scale") return number(&g.scale, 1, 2);
    if (name == "swap") return choice(&g.swap, {"flip_discard", "flip_sequential", "discard", "sequential"});
    if (name == "size") return sscanf_s(value.c_str(), "%dx%d", &g.width, &g.height) == 2 && g.width >= 64 && g.height >= 64;
    if (name == "tearing") return number(&g.tearing, 0, 1);
    if (name == "buffers") return number(&g.buffers, 1, 16);
    if (name == "latency") return number(&g.latency, 0, 16);
    if (name == "waitable") return number(&g.waitable, 0, 1);
    return name == "recreate";
}

void OnKey(WPARAM key) {
    const auto step = [](Load& load, double ms) { load.ms = (std::max)(load.ms + ms, 0.0); };
    if (key == VK_ESCAPE) g_quit = true;
    if (key == VK_UP) step(g.gpu, 1.0);
    if (key == VK_DOWN) step(g.gpu, -1.0);
    if (key == VK_RIGHT) step(g.cpu, 1.0);
    if (key == VK_LEFT) step(g.cpu, -1.0);
    if (key == 'V') g.vsync = g.vsync == 0 ? 1 : 0;
    if (key == 'A') g.aniso = g.aniso == 1 ? 16 : 1;
    if (key == 'C') {
        static int next = 0;
        g.camera = g.camera == 0 ? (next += 5) % 64 + 1 : 0;
    }
    if (key == 'W') Set("window", g.window == "windowed" ? "borderless" : g.window == "borderless" ? "exclusive" : "windowed");
    if (key == 'U') Set("unfocused", g.unfocused == "run" ? "pause" : g.unfocused == "pause" ? "minimize" : "run");
    if (key == 'M') Set("mouse", g.mouse == "free" ? "lock" : "free");
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_ACTIVATEAPP: g_active = wparam != FALSE; break;
        case WM_SIZE:        g_resized = true; break;
        case WM_KEYDOWN:     OnKey(wparam); break;
        case WM_CLOSE:       g_quit = true; return 0;
        case WM_SETCURSOR:
            if (g.mouse == "lock" && g_active && LOWORD(lparam) == HTCLIENT) return SetCursor(nullptr), TRUE;
            break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void CreateGameWindow() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"dx11_game";
    RegisterClassW(&wc);
    g_hwnd = CreateWindowExW(g.background != 0 ? WS_EX_NOACTIVATE : 0, wc.lpszClassName, L"DX11 test game", WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
    if (g_hwnd == nullptr) Check(HRESULT_FROM_WIN32(GetLastError()), "CreateWindow");
}

// Style, place and size for g.window. Exclusive fullscreen starts as a normal window; the swapchain makes it fullscreen.
void PlaceWindow() {
    const bool borderless = g.window == "borderless";
    const DWORD style = borderless ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
    RECT rect = monitor.rcMonitor;
    if (!borderless) {
        rect = {0, 0, g.width, g.height};
        AdjustWindowRectExForDpi(&rect, style, FALSE, 0, GetDpiForWindow(g_hwnd));
        OffsetRect(&rect, monitor.rcWork.left - rect.left, monitor.rcWork.top - rect.top);
    }
    SetWindowLongPtrW(g_hwnd, GWL_STYLE, static_cast<LONG_PTR>(style | (IsWindowVisible(g_hwnd) ? WS_VISIBLE : 0)));
    SetWindowPos(g_hwnd, g.background != 0 ? HWND_BOTTOM : HWND_TOP, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW | (g.background != 0 ? SWP_NOACTIVATE : 0));
}

// The lines as rectangles of their pixels, so that they can be drawn without shaders.
std::vector<RECT> TextRects(const std::wstring& text, int scale) {
    constexpr int kWidth = 640;
    constexpr int kHeight = 200;
    static uint32_t* pixels = nullptr;
    static const HDC dc = [] {
        BITMAPINFO info{};
        info.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = kWidth, .biHeight = -kHeight, .biPlanes = 1, .biBitCount = 32};
        const HDC memory = CreateCompatibleDC(nullptr);
        SelectObject(memory, CreateDIBSection(memory, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0));
        SelectObject(memory, CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                         CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, FIXED_PITCH, L"Consolas"));
        SetTextColor(memory, RGB(255, 255, 255));
        SetBkColor(memory, RGB(0, 0, 0));
        return memory;
    }();
    RECT area{0, 0, kWidth, kHeight};
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    DrawTextW(dc, text.c_str(), -1, &area, DT_NOPREFIX);
    GdiFlush();
    std::vector<RECT> rects;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const int begin = x;
            while (x < kWidth && pixels[y * kWidth + x] != 0) ++x;
            if (x > begin) rects.push_back({(begin + 8) * scale, (y + 8) * scale, (x + 8) * scale, (y + 9) * scale});
        }
    }
    return rects;
}

struct Row {
    double start, present, presented, cpu, gpu, gpu_measured;
    bool active;
};

// The constant buffer of scene.hlsl.
struct FrameConstants {
    DirectX::XMFLOAT4X4 world_to_screen, world_to_shadow;
    DirectX::XMFLOAT3 eye;
    float loop;
    DirectX::XMFLOAT3 to_sun;
    UINT layer;
};

class Graphics {
  public:
    Graphics() {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        ComPtr<ID3D11DeviceContext> context;
        Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device_, nullptr, &context),
              "D3D11CreateDevice");
        Check(context.As(&context_), "ID3D11DeviceContext1");
        Check(device_.As(&dxgi_device_), "IDXGIDevice1");
        ComPtr<IDXGIAdapter> adapter;
        Check(dxgi_device_->GetAdapter(&adapter), "GetAdapter");
        Check(adapter->GetParent(IID_PPV_ARGS(&factory_)), "IDXGIFactory5");
        const CD3D11_BUFFER_DESC constants(sizeof(FrameConstants), D3D11_BIND_CONSTANT_BUFFER);
        Check(device_->CreateBuffer(&constants, nullptr, &constants_), "CreateBuffer");
        CD3D11_BLEND_DESC over(D3D11_DEFAULT);  // for the gas, its colour is multiplied by its alpha already
        over.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
                                D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
        Check(device_->CreateBlendState(&over, &over_), "CreateBlendState");
        CD3D11_RASTERIZER_DESC sides(D3D11_DEFAULT);
        sides.FrontCounterClockwise = TRUE;  // as in glTF
        sides.CullMode = D3D11_CULL_NONE;
        Check(device_->CreateRasterizerState(&sides, &both_sides_), "CreateRasterizerState");
        sides.CullMode = D3D11_CULL_FRONT;
        Check(device_->CreateRasterizerState(&sides, &far_side_), "CreateRasterizerState");
        Create(g_ScreenVS, &screen_vs_);
        Create(g_BoxVS, &box_vs_);
        Create(g_BoxShadowVS, &box_shadow_vs_);
        Create(g_PersonVS, &person_vs_);
        Create(g_PersonShadowVS, &person_shadow_vs_);
        Create(g_OutlineVS, &outline_vs_);
        Create(g_BalloonVS, &balloon_vs_);
        Create(g_BalloonShadowVS, &balloon_shadow_vs_);
        Create(g_GasVS, &gas_vs_);
        Create(g_LoadVS, &load_vs_);
        Create(g_FinalPS, &final_ps_);
        Create(g_BoxPS, &box_ps_);
        Create(g_PersonPS, &person_ps_);
        Create(g_OutlinePS, &outline_ps_);
        Create(g_BalloonPS, &balloon_ps_);
        Create(g_GasPS, &gas_ps_);
        CreateTextures();
        CreateCharacters();
        CreateDepth(kShadowSize, kShadowSize, &shadow_depth_, &shadow_);
        CreatePicture(kLoadSize, kLoadSize, &load_target_, nullptr);
        for (Timer& timer : timers_) {
            const CD3D11_QUERY_DESC disjoint(D3D11_QUERY_TIMESTAMP_DISJOINT);
            const CD3D11_QUERY_DESC timestamp(D3D11_QUERY_TIMESTAMP);
            Check(device_->CreateQuery(&disjoint, &timer.disjoint), "CreateQuery");
            for (auto& time : timer.times) Check(device_->CreateQuery(&timestamp, &time), "CreateQuery");
        }
    }

    ~Graphics() { ReleaseSwapchain(); }

    void CreateSwapchain() {
        ReleaseSwapchain();  // flip model: only one at a time per window
        RECT client{};
        GetClientRect(g_hwnd, &client);
        const bool flip = g.swap.starts_with("flip");
        can_tear_ = flip && g.tearing != 0;
        flags_ = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH | (can_tear_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0)
                 | (flip && g.waitable != 0 ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0);
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferDesc.Width = g.window == "exclusive" ? g.width : client.right;
        desc.BufferDesc.Height = g.window == "exclusive" ? g.height : client.bottom;
        desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = flip ? (std::max)(g.buffers, 2) : g.buffers;
        desc.OutputWindow = g_hwnd;
        desc.Windowed = TRUE;
        desc.SwapEffect = g.swap == "flip_discard"      ? DXGI_SWAP_EFFECT_FLIP_DISCARD
                          : g.swap == "flip_sequential" ? DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
                          : g.swap == "sequential"      ? DXGI_SWAP_EFFECT_SEQUENTIAL
                                                        : DXGI_SWAP_EFFECT_DISCARD;
        desc.Flags = flags_;
        Check(factory_->CreateSwapChain(device_.Get(), &desc, &swapchain_), "CreateSwapChain");
        factory_->MakeWindowAssociation(g_hwnd, DXGI_MWA_NO_ALT_ENTER);
        dxgi_device_->SetMaximumFrameLatency(g.latency);  // 0: the default, 3
        ComPtr<IDXGISwapChain2> swapchain2;
        if ((flags_ & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0 && SUCCEEDED(swapchain_.As(&swapchain2))) {
            swapchain2->SetMaximumFrameLatency((std::max)(g.latency, 1));
            waitable_ = swapchain2->GetFrameLatencyWaitableObject();
        }
        CreateTarget();
        next_fullscreen_try_ = 0.0;
    }

    // After the window has changed its size, and after every change of the fullscreen state.
    void Resize() {
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        target_.Reset();
        const bool exclusive = IsExclusive();
        Check(swapchain_->ResizeBuffers(0, exclusive ? g.width : 0, exclusive ? g.height : 0, DXGI_FORMAT_UNKNOWN, flags_), "ResizeBuffers");
        CreateTarget();
    }

    bool IsExclusive() const {
        BOOL fullscreen = FALSE;
        return SUCCEEDED(swapchain_->GetFullscreenState(&fullscreen, nullptr)) && fullscreen;
    }

    // What a game does that insists on exclusive fullscreen: Windows takes it away with the focus, and only the window in front gets it.
    void KeepExclusive(double now) {
        if (now < next_fullscreen_try_ || IsExclusive()) return;
        next_fullscreen_try_ = now + 1000.0;
        DXGI_MODE_DESC mode{};
        mode.Width = g.width;
        mode.Height = g.height;
        mode.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        swapchain_->ResizeTarget(&mode);
        const HRESULT hr = swapchain_->SetFullscreenState(TRUE, nullptr);
        printf("%.0f exclusive fullscreen: 0x%08lX\n", now, static_cast<unsigned long>(hr));
        Resize();
    }

    void WaitForLatency() const {
        if (waitable_ != nullptr) WaitForSingleObject(waitable_, 1000);
    }

    // `row`: its gpu_measured is filled in some frames later. `seconds`: since the start of the game.
    void Draw(double gpu_ms, size_t row, std::deque<Row>* rows, double seconds, const std::vector<RECT>& text) {
        ReadTimers(rows);
        SetFrame(seconds);
        Timer& timer = timers_[row % timers_.size()];
        const bool measure = !timer.used;
        const auto time = [&](int i) {
            if (measure) context_->End(timer.times[i].Get());
        };
        if (measure) context_->Begin(timer.disjoint.Get());

        time(0);
        const float nothing[] = {0.0f, 0.0f, 0.0f, 0.0f};
        context_->ClearDepthStencilView(shadow_depth_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        context_->ClearDepthStencilView(scene_depth_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        context_->ClearRenderTargetView(scene_target_.Get(), nothing);
        Pass pass{.depth = shadow_depth_.Get(), .width = kShadowSize, .height = kShadowSize};
        DrawPass(pass, box_shadow_vs_, nullptr, kBoxVertices, kBoxes);
        DrawPass(pass, balloon_shadow_vs_, nullptr, kBalloonVertices, kCharacters);
        pass.sides = both_sides_.Get();
        DrawCharacters(pass, person_shadow_vs_, nullptr);
        pass = {.target = scene_target_.Get(), .depth = scene_depth_.Get(), .width = scene_width_, .height = scene_height_,
                .inputs = {textures_.Get(), shadow_.Get()}};
        DrawPass(pass, box_vs_, box_ps_, kBoxVertices, kBoxes);
        DrawPass(pass, balloon_vs_, balloon_ps_, kBalloonVertices, kCharacters);
        pass.sides = both_sides_.Get();
        DrawCharacters(pass, person_vs_, person_ps_);
        pass.sides = far_side_.Get();
        DrawCharacters(pass, outline_vs_, outline_ps_);
        pass.sides = nullptr;
        pass.depth = nullptr;  // the gas reads it
        pass.inputs[2] = scene_depth_view_.Get();
        pass.blend = over_.Get();
        DrawPass(pass, gas_vs_, gas_ps_, kGasVertices, kCharacters * kPuffs);
        time(1);
        // The rest of the wanted time: more surfaces like those of the scene, into a texture that is not shown.
        const UINT surfaces = static_cast<UINT>((std::clamp)((gpu_ms - scene_ms_) / ms_per_surface_, 0.0, 100000.0));
        if (surfaces > 0) {
            DrawPass({.target = load_target_.Get(), .width = kLoadSize, .height = kLoadSize, .inputs = {textures_.Get(), shadow_.Get()}},
                     load_vs_, box_ps_, 3, surfaces);
        }
        time(2);
        if (measure) {
            context_->End(timer.disjoint.Get());
            timer.used = true;
            timer.row = row;
            timer.surfaces = surfaces;
        }

        // With VSync the GPU has to wait for the back buffer: not in the middle of the work above, the timer would count it.
        context_->Flush();
        DrawPass({.target = target_.Get(), .width = width_, .height = height_, .inputs = {nullptr, nullptr, nullptr, scene_.Get()}},
                 screen_vs_, final_ps_, 3, 1);
        const auto draw_text = [&](const std::vector<RECT>& rects, float brightness) {
            const float colour[] = {brightness, brightness, brightness, 1.0f};
            if (!rects.empty()) context_->ClearView(target_.Get(), colour, rects.data(), static_cast<UINT>(rects.size()));
        };
        std::vector<RECT> shadow = text;
        for (RECT& rect : shadow) OffsetRect(&rect, rect.bottom - rect.top, rect.bottom - rect.top);
        draw_text(shadow, 0.0f);
        draw_text(text, 1.0f);
    }

    void Present() {
        const bool tear = can_tear_ && g.vsync == 0 && !IsExclusive();
        Check(swapchain_->Present(g.vsync, tear ? DXGI_PRESENT_ALLOW_TEARING : 0), "Present");
    }

    int height() const { return height_; }
    double scene_ms() const { return scene_ms_; }

  private:
    static float Random(UINT n) {  // as in scene.hlsl
        n = (n ^ 61) ^ (n >> 16);
        n *= 9;
        n ^= n >> 4;
        n *= 0x27d4eb2d;
        n ^= n >> 15;
        return static_cast<float>(n & 0xffff) / 65535.0f;
    }

    // As in scene.hlsl.
    static constexpr UINT kBoxVertices = 36;
    static constexpr UINT kBoxes = 2 + 2 * 32 * 32;
    static constexpr UINT kCharacters = 64;
    static constexpr UINT kBalloonVertices = 6 * 48 * (2 * 12 + 1);
    static constexpr UINT kGasVertices = 6;
    static constexpr UINT kPuffs = 128;  // per character

    static constexpr LONG kShadowSize = 4096;
    static constexpr LONG kLoadSize = 256;
    static constexpr UINT kTextureSize = 1024;

    struct Timer {
        ComPtr<ID3D11Query> disjoint;
        std::array<ComPtr<ID3D11Query>, 3> times;  // before the scene, after it, after the rest of the work
        bool used = false;
        size_t row = 0;
        UINT surfaces = 0;
    };

    struct Pass {
        ID3D11RenderTargetView* target = nullptr;
        ID3D11DepthStencilView* depth = nullptr;
        LONG width = 0;
        LONG height = 0;
        std::array<ID3D11ShaderResourceView*, 4> inputs{};  // textures, shadow map, depth, picture
        ID3D11BlendState* blend = nullptr;
        ID3D11RasterizerState* sides = nullptr;
    };

    struct Material {
        ComPtr<ID3D11Buffer> constants;
        ComPtr<ID3D11ShaderResourceView> paint;
        UINT first_index = 0;
        UINT indices = 0;
        bool outline = false;
    };

    template <size_t size>
    void Create(const BYTE (&code)[size], ComPtr<ID3D11VertexShader>* shader) {
        Check(device_->CreateVertexShader(code, size, nullptr, shader->GetAddressOf()), "CreateVertexShader");
    }
    template <size_t size>
    void Create(const BYTE (&code)[size], ComPtr<ID3D11PixelShader>* shader) {
        Check(device_->CreatePixelShader(code, size, nullptr, shader->GetAddressOf()), "CreatePixelShader");
    }

    void SetConstants(const FrameConstants& frame) {
        context_->UpdateSubresource(constants_.Get(), 0, nullptr, &frame, 0, 0);
        context_->VSSetConstantBuffers(0, 1, constants_.GetAddressOf());
        context_->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    void SetPass(const Pass& pass, const ComPtr<ID3D11VertexShader>& vs, const ComPtr<ID3D11PixelShader>& ps) {
        const CD3D11_VIEWPORT viewport(0.0f, 0.0f, static_cast<float>(pass.width), static_cast<float>(pass.height));
        context_->OMSetRenderTargets(1, &pass.target, pass.depth);  // before the inputs: one of them can still be bound as target
        context_->PSSetShaderResources(0, static_cast<UINT>(pass.inputs.size()), pass.inputs.data());
        context_->RSSetViewports(1, &viewport);
        context_->RSSetState(pass.sides);
        context_->OMSetBlendState(pass.blend, nullptr, 0xffffffff);
        context_->VSSetShader(vs.Get(), nullptr, 0);
        context_->PSSetShader(ps.Get(), nullptr, 0);
    }

    void DrawPass(const Pass& pass, const ComPtr<ID3D11VertexShader>& vs, const ComPtr<ID3D11PixelShader>& ps, UINT vertices, UINT instances) {
        SetPass(pass, vs, ps);
        context_->DrawInstanced(vertices, instances, 0, 0);
    }

    void DrawCharacters(const Pass& pass, const ComPtr<ID3D11VertexShader>& vs, const ComPtr<ID3D11PixelShader>& ps) {
        SetPass(pass, vs, ps);
        for (const Material& material : materials_) {
            if (vs == outline_vs_ && !material.outline) continue;
            context_->VSSetConstantBuffers(1, 1, material.constants.GetAddressOf());
            context_->PSSetConstantBuffers(1, 1, material.constants.GetAddressOf());
            context_->PSSetShaderResources(7, 1, material.paint.GetAddressOf());
            context_->DrawIndexedInstanced(material.indices, kCharacters, material.first_index, 0, 0);
        }
    }

    // The same place at the same time in every run: the camera flies in a circle, two rounds a minute, or stays with one character.
    void SetFrame(double seconds) {
        using namespace DirectX;
        const double loop = std::fmod(seconds / 60.0, 1.0);
        const float angle = XM_2PI * (g.camera == 0 ? static_cast<float>(std::fmod(2.0 * loop, 1.0)) : static_cast<float>(g.camera - 1) / kCharacters);
        const XMVECTOR up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        const XMVECTOR outward = XMVectorSet(std::cos(angle), 0.0f, std::sin(angle), 0.0f);
        const XMVECTOR along = XMVectorSet(-std::sin(angle), 0.0f, std::cos(angle), 0.0f);
        XMVECTOR eye = 40.0f * outward + 3.0f * up;
        XMVECTOR ahead = along - outward;
        if (g.camera != 0) {
            const UINT who = g.camera - 1;
            const double time = std::fmod(6.0 * loop + Random(who + 300), 1.0);
            const float height = heights_[static_cast<size_t>(time * heights_.size()) % heights_.size()];
            const XMVECTOR place = (34.3f + 2.4f * (who % 2)) * outward;
            eye = place + 1.8f * outward + 2.0f * along + (1.3f + 0.9f * height) * up;
            ahead = place + (1.15f + height) * up - eye;
        }
        const XMVECTOR to_sun = XMVector3Normalize(XMVectorSet(0.55f, 0.65f, -0.5f, 0.0f));
        FrameConstants frame{.loop = static_cast<float>(loop)};
        XMStoreFloat3(&frame.eye, eye);
        XMStoreFloat3(&frame.to_sun, to_sun);
        XMStoreFloat4x4(&frame.world_to_screen,
                        XMMatrixLookToLH(eye, ahead, up)
                            * XMMatrixPerspectiveFovLH(1.0f, static_cast<float>(width_) / static_cast<float>(height_), 0.1f, 400.0f));
        XMStoreFloat4x4(&frame.world_to_shadow, XMMatrixLookToLH(200.0f * to_sun, -to_sun, up) * XMMatrixOrthographicLH(260.0f, 260.0f, 1.0f, 400.0f));
        SetConstants(frame);
        if (sampler_aniso_ != g.aniso) CreateSamplers();
        ID3D11SamplerState* const samplers[] = {texture_sampler_.Get(), shadow_sampler_.Get()};
        context_->PSSetSamplers(0, 2, samplers);
        ID3D11ShaderResourceView* const character[] = {skin_.Get(), bones_.Get(), balloons_.Get()};
        context_->VSSetShaderResources(4, 3, character);
        context_->IASetIndexBuffer(indices_.Get(), DXGI_FORMAT_R32_UINT, 0);
    }

    void CreateSamplers() {
        sampler_aniso_ = g.aniso;
        CD3D11_SAMPLER_DESC desc(D3D11_DEFAULT);
        desc.AddressU = desc.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
        desc.Filter = g.aniso > 1 ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        desc.MaxAnisotropy = g.aniso;
        Check(device_->CreateSamplerState(&desc, &texture_sampler_), "CreateSamplerState");
        desc = CD3D11_SAMPLER_DESC(D3D11_DEFAULT);
        desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        desc.ComparisonFunc = D3D11_COMPARISON_LESS;
        desc.AddressU = desc.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
        std::fill(std::begin(desc.BorderColor), std::end(desc.BorderColor), 1.0f);  // no shadow outside of the map
        Check(device_->CreateSamplerState(&desc, &shadow_sampler_), "CreateSamplerState");
    }

    // The four textures of scene.hlsl, with mipmaps.
    void CreateTextures() {
        ComPtr<ID3D11PixelShader> texture_ps;
        Create(g_TexturePS, &texture_ps);
        CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, kTextureSize, kTextureSize, 4, 0,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        ComPtr<ID3D11Texture2D> texture;
        Check(device_->CreateTexture2D(&desc, nullptr, &texture), "CreateTexture2D");
        Check(device_->CreateShaderResourceView(texture.Get(), nullptr, &textures_), "CreateShaderResourceView");
        for (UINT layer = 0; layer < desc.ArraySize; ++layer) {
            const CD3D11_RENDER_TARGET_VIEW_DESC view(D3D11_RTV_DIMENSION_TEXTURE2DARRAY, desc.Format, 0, layer, 1);
            ComPtr<ID3D11RenderTargetView> target;
            Check(device_->CreateRenderTargetView(texture.Get(), &view, &target), "CreateRenderTargetView");
            SetConstants({.layer = layer});
            DrawPass({.target = target.Get(), .width = kTextureSize, .height = kTextureSize}, screen_vs_, texture_ps, 3, 1);
        }
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        context_->GenerateMips(textures_.Get());
    }

    void CreateCharacters() {
        std::vector<BYTE> file;
        const BYTE* data = nullptr;
        size_t size = 0;
        if (g.character.empty()) {
            const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(1), RT_RCDATA);
            data = static_cast<const BYTE*>(LockResource(LoadResource(nullptr, resource)));
            size = SizeofResource(nullptr, resource);
        } else {
            std::ifstream stream(Path(g.character), std::ios::binary);
            file.assign(std::istreambuf_iterator<char>(stream), {});
            if (file.empty()) throw std::runtime_error("cannot read " + g.character);
            data = file.data();
            size = file.size();
        }
        const Character character = LoadCharacter(data, size);
        CreateInput(character.vertices, &skin_);
        CreateInput(character.bones, &bones_);
        CreateInput(character.balloons, &balloons_);
        for (const Character::Balloon& balloon : character.balloons) heights_.push_back(balloon.height);
        CreateBuffer(CD3D11_BUFFER_DESC(static_cast<UINT>(character.indices.size() * sizeof(UINT)), D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_IMMUTABLE),
                     character.indices.data(), &indices_);
        std::vector<ComPtr<ID3D11ShaderResourceView>> paints;
        for (const Character::Image& image : character.images) {
            CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, image.width, image.height, 1, 0, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
            desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
            ComPtr<ID3D11Texture2D> texture;
            Check(device_->CreateTexture2D(&desc, nullptr, &texture), "CreateTexture2D");
            context_->UpdateSubresource(texture.Get(), 0, nullptr, image.pixels.data(), 4 * image.width, 0);
            Check(device_->CreateShaderResourceView(texture.Get(), nullptr, &paints.emplace_back()), "CreateShaderResourceView");
            context_->GenerateMips(paints.back().Get());
        }
        for (const Character::Material& m : character.materials) {
            Material& material = materials_.emplace_back(Material{.paint = paints[m.image], .first_index = m.first_index, .indices = m.indices, .outline = m.outline});
            CreateBuffer(CD3D11_BUFFER_DESC(sizeof(m.constants), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_IMMUTABLE), &m.constants, &material.constants);
        }
    }

    void CreateBuffer(const D3D11_BUFFER_DESC& desc, const void* data, ComPtr<ID3D11Buffer>* buffer) {
        const D3D11_SUBRESOURCE_DATA content{data};
        Check(device_->CreateBuffer(&desc, &content, buffer->GetAddressOf()), "CreateBuffer");
    }

    template <typename T>
    void CreateInput(const std::vector<T>& data, ComPtr<ID3D11ShaderResourceView>* view) {
        ComPtr<ID3D11Buffer> buffer;
        CreateBuffer(CD3D11_BUFFER_DESC(static_cast<UINT>(data.size() * sizeof(T)), D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_IMMUTABLE, 0,
                                        D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(T)), data.data(), &buffer);
        Check(device_->CreateShaderResourceView(buffer.Get(), nullptr, view->GetAddressOf()), "CreateShaderResourceView");
    }

    void CreateDepth(LONG width, LONG height, ComPtr<ID3D11DepthStencilView>* target, ComPtr<ID3D11ShaderResourceView>* view) {
        const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R32_TYPELESS, width, height, 1, 1, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
        const CD3D11_DEPTH_STENCIL_VIEW_DESC as_target(D3D11_DSV_DIMENSION_TEXTURE2D, DXGI_FORMAT_D32_FLOAT);
        const CD3D11_SHADER_RESOURCE_VIEW_DESC as_input(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_FLOAT, 0, 1);
        ComPtr<ID3D11Texture2D> texture;
        Check(device_->CreateTexture2D(&desc, nullptr, &texture), "CreateTexture2D");
        Check(device_->CreateDepthStencilView(texture.Get(), &as_target, target->ReleaseAndGetAddressOf()), "CreateDepthStencilView");
        Check(device_->CreateShaderResourceView(texture.Get(), &as_input, view->ReleaseAndGetAddressOf()), "CreateShaderResourceView");
    }

    void CreatePicture(LONG width, LONG height, ComPtr<ID3D11RenderTargetView>* target, ComPtr<ID3D11ShaderResourceView>* view) {
        const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        ComPtr<ID3D11Texture2D> texture;
        Check(device_->CreateTexture2D(&desc, nullptr, &texture), "CreateTexture2D");
        Check(device_->CreateRenderTargetView(texture.Get(), nullptr, target->ReleaseAndGetAddressOf()), "CreateRenderTargetView");
        if (view != nullptr) {
            Check(device_->CreateShaderResourceView(texture.Get(), nullptr, view->ReleaseAndGetAddressOf()), "CreateShaderResourceView");
        }
    }

    void CreateTarget() {
        ComPtr<ID3D11Texture2D> buffer;
        Check(swapchain_->GetBuffer(0, IID_PPV_ARGS(&buffer)), "GetBuffer");
        Check(device_->CreateRenderTargetView(buffer.Get(), nullptr, &target_), "CreateRenderTargetView");
        D3D11_TEXTURE2D_DESC desc{};
        buffer->GetDesc(&desc);
        width_ = static_cast<LONG>(desc.Width);
        height_ = static_cast<LONG>(desc.Height);
        scene_width_ = std::lround(width_ * g.scale);
        scene_height_ = std::lround(height_ * g.scale);
        CreatePicture(scene_width_, scene_height_, &scene_target_, &scene_);
        CreateDepth(scene_width_, scene_height_, &scene_depth_, &scene_depth_view_);
    }

    void ReleaseSwapchain() {
        if (swapchain_ == nullptr) return;
        swapchain_->SetFullscreenState(FALSE, nullptr);  // it must not be released in fullscreen
        if (waitable_ != nullptr) CloseHandle(waitable_);
        waitable_ = nullptr;
        target_.Reset();
        swapchain_.Reset();
        context_->ClearState();
        context_->Flush();
    }

    // Keeps the GPU work at the wanted time: how long the scene and one more surface take depends on the GPU and on its clock.
    void ReadTimers(std::deque<Row>* rows) {
        const auto read = [this](ID3D11Query* query, auto* data, UINT flags) {
            return context_->GetData(query, data, sizeof(*data), flags) == S_OK;
        };
        for (Timer& timer : timers_) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
            UINT64 times[3]{};
            if (!timer.used || !read(timer.disjoint.Get(), &disjoint, D3D11_ASYNC_GETDATA_DONOTFLUSH) || !read(timer.times[0].Get(), &times[0], 0)
                || !read(timer.times[1].Get(), &times[1], 0) || !read(timer.times[2].Get(), &times[2], 0)) {
                continue;
            }
            timer.used = false;
            if (disjoint.Disjoint) continue;
            const double scene_ms = static_cast<double>(times[1] - times[0]) * 1000.0 / static_cast<double>(disjoint.Frequency);
            const double rest_ms = static_cast<double>(times[2] - times[1]) * 1000.0 / static_cast<double>(disjoint.Frequency);
            (*rows)[timer.row].gpu_measured = scene_ms + rest_ms;
            scene_ms_ += 0.1 * (scene_ms - scene_ms_);
            if (timer.surfaces >= 4) ms_per_surface_ += 0.1 * (rest_ms / timer.surfaces - ms_per_surface_);
        }
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext1> context_;
    ComPtr<IDXGIDevice1> dxgi_device_;
    ComPtr<IDXGIFactory5> factory_;
    ComPtr<IDXGISwapChain> swapchain_;
    ComPtr<ID3D11RenderTargetView> target_;
    ComPtr<ID3D11Buffer> constants_;
    ComPtr<ID3D11BlendState> over_;
    ComPtr<ID3D11RasterizerState> both_sides_, far_side_;
    ComPtr<ID3D11VertexShader> screen_vs_, box_vs_, box_shadow_vs_, person_vs_, person_shadow_vs_, outline_vs_, balloon_vs_, balloon_shadow_vs_, gas_vs_, load_vs_;
    ComPtr<ID3D11PixelShader> final_ps_, box_ps_, person_ps_, outline_ps_, balloon_ps_, gas_ps_;
    ComPtr<ID3D11SamplerState> texture_sampler_, shadow_sampler_;
    int sampler_aniso_ = 0;
    ComPtr<ID3D11ShaderResourceView> textures_, shadow_, scene_, scene_depth_view_;
    ComPtr<ID3D11ShaderResourceView> skin_, bones_, balloons_;
    ComPtr<ID3D11Buffer> indices_;
    std::vector<Material> materials_;
    std::vector<float> heights_;  // of the characters above the floor, in every frame of their movement
    ComPtr<ID3D11DepthStencilView> shadow_depth_, scene_depth_;
    ComPtr<ID3D11RenderTargetView> scene_target_, load_target_;
    std::array<Timer, 8> timers_;
    HANDLE waitable_ = nullptr;
    UINT flags_ = 0;
    bool can_tear_ = false;
    LONG width_ = 0;
    LONG height_ = 0;
    LONG scene_width_ = 0;
    LONG scene_height_ = 0;
    double scene_ms_ = 0.5;  // guesses, ReadTimers corrects them within some frames
    double ms_per_surface_ = 0.05;
    double next_fullscreen_try_ = 0.0;
};

struct Step {
    double at;  // seconds after the start
    std::string name;
    std::string value;
};

// "--at <seconds>": the options behind it only count from then on.
std::vector<Step> ParseCommandLine() {
    int count = 0;
    wchar_t** const args = CommandLineToArgvW(GetCommandLineW(), &count);
    const auto utf8 = [](const wchar_t* text) {
        std::string result(WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr), 0);
        WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), static_cast<int>(result.size()), nullptr, nullptr);
        result.pop_back();  // the 0 at the end
        return result;
    };
    std::vector<Step> steps;
    double at = 0.0;
    for (int i = 1; i < count; i += 2) {
        const std::string name = utf8(args[i]);
        if (!name.starts_with("--") || i + 1 >= count) throw std::runtime_error("expected --<option> <value> at " + name);
        const std::string value = utf8(args[i + 1]);
        if (name != "--at") {
            steps.push_back({at, name.substr(2), value});
        } else if (!Number(value, 0, 1000000, &at)) {
            throw std::runtime_error("no time in seconds: --at " + value);
        }
    }
    LocalFree(args);
    std::stable_sort(steps.begin(), steps.end(), [](const Step& a, const Step& b) { return a.at < b.at; });
    return steps;
}

void Apply(const Step& step) {
    if (!Set(step.name, step.value)) throw std::runtime_error("unknown option or value: --" + step.name + " " + step.value);
}

void LockMouse() {
    RECT rect{};
    GetClientRect(g_hwnd, &rect);
    MapWindowPoints(g_hwnd, nullptr, reinterpret_cast<POINT*>(&rect), 2);
    ClipCursor(&rect);
    SetCursorPos((rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2);
}

void WriteLog(const std::deque<Row>& rows) {
    FILE* file = nullptr;
    if (_wfopen_s(&file, Path(g.log).c_str(), L"w") != 0 || file == nullptr) throw std::runtime_error("cannot write " + g.log);
    fprintf(file, "start_ms,present_ms,presented_ms,cpu_ms,gpu_ms,gpu_measured_ms,active\n");
    for (const Row& row : rows) {
        fprintf(file, "%.4f,%.4f,%.4f,%.3f,%.3f,%.3f,%d\n", row.start, row.present, row.presented, row.cpu, row.gpu, row.gpu_measured,
                row.active ? 1 : 0);
    }
    fclose(file);
}

void Run() {
    const std::vector<Step> steps = ParseCommandLine();
    size_t step = 0;
    for (; step < steps.size() && steps[step].at <= 0.0; ++step) Apply(steps[step]);
    timeBeginPeriod(1);
    CreateGameWindow();
    Graphics graphics;
    std::deque<Row> rows;  // not a vector: that copies everything whenever it grows, which is a hitch
    std::vector<RECT> text;
    const double begin = NowMs();
    double next_frame = begin;
    double next_text = begin;
    size_t text_frames = 0;
    bool was_active = false;
    while (!g_quit) {
        for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        const double now = NowMs();
        for (; step < steps.size() && now - begin >= steps[step].at * 1000.0; ++step) {
            printf("%.0f --%s %s\n", now, steps[step].name.c_str(), steps[step].value.c_str());
            Apply(steps[step]);
        }
        if (g.seconds > 0.0 && now - begin >= g.seconds * 1000.0) break;
        if (g_rebuild && !IsIconic(g_hwnd)) {
            g_rebuild = false;
            PlaceWindow();
            graphics.CreateSwapchain();
            g_resized = false;
        }

        const bool active = g.focus == "poll" ? GetForegroundWindow() == g_hwnd : g_active;
        if (active != was_active) {
            printf("%.0f %s\n", now, active ? "active" : "not active");
            if (!active) ClipCursor(nullptr);
            if (!active && g.unfocused == "minimize") ShowWindow(g_hwnd, SW_MINIMIZE);
        }
        was_active = active;
        if ((!active && g.unfocused != "run") || now < g_loading_until) {  // no frames, but the window answers
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
            continue;
        }
        if (active && g.window == "exclusive") graphics.KeepExclusive(now);
        if (g_resized && !IsIconic(g_hwnd)) {
            g_resized = false;
            graphics.Resize();
        }
        if (active && g.mouse == "lock") LockMouse();

        graphics.WaitForLatency();
        if (g.fps > 0.0) {  // the game's own limit
            next_frame = (std::max)(next_frame + 1000.0 / g.fps, NowMs() - 1.0);
            if (const double left = next_frame - NowMs(); left > 1.0) {
                // Not Sleep(1): while other windows cover the game, Windows 11 makes up to 16 ms of it.
                static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
                const LARGE_INTEGER due{.QuadPart = -static_cast<LONGLONG>((left - 1.0) * 10000.0)};  // in 100 ns
                if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
            }
            while (NowMs() < next_frame) YieldProcessor();
        }

        const size_t frame = rows.size();
        Row row{.start = NowMs(), .cpu = g.cpu.At(frame), .gpu = g.gpu.At(frame), .active = active};
        while (NowMs() < row.start + row.cpu) YieldProcessor();
        if (g.hud == 0) text.clear();
        if (g.hud != 0 && row.start >= next_text) {
            wchar_t lines[512];
            swprintf_s(lines, L"DX11 %hs  %hs  vsync %d  tearing %d  buffers %d  scale %.1f  aniso %d\n%.1f fps  limit %.0f\n"
                       L"cpu %hs   gpu %hs, the scene alone %.1f ms\n%hs  unfocused: %hs\n"
                       L"up/down gpu  left/right cpu  V vsync  A aniso  C camera  W window  U unfocused  M mouse",
                       graphics.IsExclusive() ? "exclusive" : g.window == "exclusive" ? "wants exclusive" : g.window.c_str(), g.swap.c_str(),
                       g.vsync, g.tearing, g.buffers, g.scale, g.aniso, 1000.0 * (rows.size() - text_frames) / (row.start - next_text + 500.0),
                       g.fps, g.cpu.Text().c_str(), g.gpu.Text().c_str(), graphics.scene_ms(), active ? "active" : "not active",
                       g.unfocused.c_str());
            text = TextRects(lines, (std::max)(graphics.height() / 540, 1));
            text_frames = rows.size();
            next_text = row.start + 500.0;
        }
        rows.push_back(row);
        graphics.Draw(row.gpu, frame, &rows, (row.start - begin) / 1000.0, text);
        rows.back().present = NowMs();
        graphics.Present();
        rows.back().presented = NowMs();
    }
    ClipCursor(nullptr);
    if (!g.log.empty()) WriteLog(rows);
    printf("%zu frames, %.1f fps, the scene alone takes the GPU %.2f ms\n", rows.size(), 1000.0 * rows.size() / (NowMs() - begin), graphics.scene_ms());
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // A game has no console: write to the one it was started from, unless the output goes to a file or a pipe.
    bool readable = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_UNKNOWN;
    if (!readable && AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* file = nullptr;
        readable = freopen_s(&file, "CONOUT$", "w", stdout) == 0;
    }
    try {
        Run();
    } catch (const std::exception& error) {
        printf("error: %s\n", error.what());
        fflush(stdout);
        if (!readable) MessageBoxA(nullptr, error.what(), "DX11 test game", MB_ICONERROR);
        return 1;
    }
    fflush(stdout);
    return 0;
}
