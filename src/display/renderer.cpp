// Renderer -- DX11 + D2D + ImGui overlay.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <ole2.h>
#include <d3d11.h>
#include <d3d11on12.h>
#include <d3d11sdklayers.h>   // ID3D11InfoQueue
#include <d3d12.h>
#include <d3d12sdklayers.h>   // ID3D12Debug, ID3D12InfoQueue
#include <dxgi1_2.h>
#include <dxgi1_4.h>   // IDXGISwapChain3::GetCurrentBackBufferIndex
#include <wrl/client.h>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

#include <cstring>
#include <cstdio>
#include <vector>
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>

#include "display/renderer.h"
#include "display/rasterizer.h"
#include "display/mda_display.h"
#include "display/cga_display.h"
#include "display/ega_display.h"
#include "display/board_view.h"
#include "display/bezel_codec.h"
#include "isa/isa_cga.h"
#include "isa/isa_ega.h"
#include "isa/serial_mouse.h"
#include "core/scheduler.h"
#include "ic/ic_8088.h"
#include "isa/isa_mda.h"
#include "debug/memory_view.h"
#include "test/test_keyboard.h"
#include "isa/isa_fdc.h"
#include "core/save_state.h"
#include <nfd.h>
#include <future>
#include <thread>
#include <filesystem>
#include <fstream>
#include <memory>
#include "ic/ic_8237a.h"
#include "ic/ic_8253.h"
#include "ic/ic_8259a.h"
#include "ic/ic_8284a.h"
#include <d3dcompiler.h>
#include <Zydis/Zydis.h>
#include <spdlog/spdlog.h>
#include <cinttypes>
#include <cmath>
#include <chrono>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

using Microsoft::WRL::ComPtr;

namespace bench {

static constexpr int MDA_COLS = 80;
static constexpr int MDA_ROWS = 25;

// ========================================================================
// DX11 + D2D + ImGui state
// ========================================================================

struct DxState {
    HWND hwnd = nullptr;
    int winW = 0, winH = 0;
    float cellW = 0, cellH = 0;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain3> swapChain;   // 3 for GetCurrentBackBufferIndex
    // View of the CURRENT back buffer. Repointed each frame by begin_frame();
    // all existing render code keeps using rtv without knowing about flipping.
    ComPtr<ID3D11RenderTargetView> rtv;

    // D3D11On12: the D3D11 device above is a mapping layer on top of a real
    // D3D12 device. All existing D3D11 rendering is unchanged; this exists so
    // D3D12-only features (DXR) can be added later without a rewrite.
    //
    // The swap chain belongs to the D3D12 queue, so every back buffer must be
    // wrapped via CreateWrappedResource -- with FLIP_DISCARD the buffer rotates
    // each Present, so wrapping only buffer 0 corrupts 11on12's state tracking
    // and removes the device.
    static constexpr UINT kBackBufferCount = 2;
    ComPtr<ID3D12Device> device12;
    ComPtr<ID3D12CommandQueue> queue12;
    ComPtr<ID3D11On12Device> device11on12;
    ComPtr<ID3D11Resource> wrapped_bb[kBackBufferCount];
    ComPtr<ID3D11RenderTargetView> bb_rtv[kBackBufferCount];
    UINT frame_index = 0;      // current back buffer
    bool frame_acquired = false;

    // Fence for draining the GPU before destroying swap chain buffers:
    // ctx->Flush() only submits work, it does not wait for completion.
    ComPtr<ID3D12Fence> fence12;
    UINT64 fence_value = 0;
    HANDLE fence_event = nullptr;
    void wait_for_gpu();


    // Fullscreen blit resources (for texture-based rasterizers like CGA)
    ComPtr<ID3D11VertexShader> blit_vs;
    ComPtr<ID3D11PixelShader> blit_ps;
    ComPtr<ID3D11SamplerState> blit_sampler;
    ComPtr<ID3D11Buffer> blit_cb;  // UV rect constant buffer

    // CRT scaler intermediate: decoded source (composite or RGBI) rendered
    // 1:1 at dot resolution, then CRT-scaled to the back buffer.
    ComPtr<ID3D11Texture2D> crt_src_tex;
    ComPtr<ID3D11RenderTargetView> crt_src_rtv;
    ComPtr<ID3D11ShaderResourceView> crt_src_srv;

    // P22 phosphor persistence (ping-pong, dot resolution, linear light).
    ComPtr<ID3D11Texture2D> phos_tex[2];
    ComPtr<ID3D11RenderTargetView> phos_rtv[2];
    ComPtr<ID3D11ShaderResourceView> phos_srv[2];
    ComPtr<ID3D11PixelShader> phos_ps;
    int phos_cur = 0;
    uint64_t phos_clk = 0;
    bool crt_scaler = true;

    // Bezel monitor composite (fullscreen only): studio plate + LED layer +
    // warp-mapped tube + measured per-lobe moment glow, all Cycles-baked
    // (assets/crt_composite/bezel_pack.bin, built by scratch/webtune/pack_dx.py).
    // The tube shows the FULL painted scan -- border/overscan from the real
    // 3D9 register data in the dot stream -- so H/V size scale deflection
    // like the real pots, not an active-area crop.
    bool bezel_mode = true;
    bool bezel_loaded = false;
    ComPtr<ID3D11PixelShader> bezel_ps;
    ComPtr<ID3D11Buffer> bezel_cb;
    ComPtr<ID3D11SamplerState> bezel_samp_lin;
    ComPtr<ID3D11ShaderResourceView> bezel_srv[9];  // plate led warp dmean dcov dw gmean gcov gw
    ComPtr<ID3D11Texture2D> tube_tex;                // CRT-scaled scan, mipped
    ComPtr<ID3D11RenderTargetView> tube_rtv;
    ComPtr<ID3D11ShaderResourceView> tube_srv;
    static constexpr int TUBE_W = 2048, TUBE_H = 1536;

    // HV supply droop under beam load: the tube's 1x1 mip is the frame's
    // average beam current; a staging ring reads it back without stalling,
    // and a first-order lag models the high-voltage rail drooping as the
    // beam draws more current (bright pictures load it harder).
    ComPtr<ID3D11Texture2D> beam_ring[3];
    uint64_t beam_ring_n = 0;
    float hv_load = 0.0f;                            // filtered beam current 0..1
    std::chrono::steady_clock::time_point hv_load_t{};
    // Vertical hold: injection-locked oscillator model. The sweep free-runs
    // below the 59.92 Hz field rate and the signal's vsync re-triggers it
    // only near ramp end, so a vsync phase jump (mode change) makes the
    // picture roll up into lock at the beat rate. 56.25 Hz default derived
    // from frame-stepped video of a real 5153 mode change (half a screen
    // of roll in 8 fields). At exactly the field rate: instant lock.
    double vosc_phase = 0.0;       // top-of-picture offset (0 = locked)
    double vosc_period = 0.0;      // entrained field period (oscillator locks
                                   // to the SIGNAL's rate, not an absolute Hz)
    uint64_t vosc_last_vsync = 0;  // last processed signal vsync CLK
    float v_roll = 0.0f;           // displayed roll (offset applied to tube)

    // Cathode thermionics: heater temperature state (0 = cold, 1 = operating).
    // Light output follows Richardson-Dushman emission, so the tube is dark
    // below ~70% temperature -- cold starts fade in over seconds, quick power
    // blips barely dim.
    float cathode_temp = 0.0f;
    uint64_t cath_clk = 0;
    bool prev_bz_power = true;

    // Tuner values (exported from the web console session). The size/
    // center trims are CGA-tuned; the EGA painted window needs none
    // (overridden to 1.0/0.0 at startup when an EGA is installed).
    float bz_hsize = 1.075f, bz_vsize = 1.229f, bz_hpos = 0.022f, bz_vpos = 0.030f;
    float bz_hv_droop = 1.0f;  // HV droop strength (0 = perfectly regulated supply)
    float bz_vhold = 59.92f;   // V-HOLD: 59.92 = locked; lower = rolls
    float bz_persist = 1.0f;   // phosphor persistence scale (1 = P22 spec)
    float bz_bright = 0.000f, bz_contrast = 1.0f, bz_gain = 1.0f;
    float bz_glow = 1.0f, bz_bench = 0.5f;
    float bz_zoom = 1.14f;   // overscan crop: trims dead plate margin
    bool bz_power = true;
    bool load_bezel_pack(const char* path);

    // Fullscreen (borderless) state -- Alt+Enter toggle.
    bool fullscreen = false;
    WINDOWPLACEMENT saved_placement = { sizeof(WINDOWPLACEMENT) };
    LONG saved_style = 0;
    bool resize_pending = false;
    int resize_w = 0, resize_h = 0;

    void toggle_fullscreen();
    void request_resize(int w, int h) { resize_pending = true; resize_w = w; resize_h = h; }
    void apply_resize();
    bool create_backbuffer_rtv();
    void release_backbuffer_rtv();
    void begin_frame();   // acquire current back buffer, point rtv at it

    // Active display rasterizer (MDA or CGA, owned by renderer)
    std::unique_ptr<Rasterizer> rasterizer;

    // Bus probe (signal pool indices for bus analyzer)
    const BusProbe* bus_probe = nullptr;
    bool bus_view_open = false;

    // PCB board view
    BoardView board_view;

    // MHz tracking
    const uint64_t* clk_cycles = nullptr;
    uint64_t last_cycles = 0;
    std::chrono::steady_clock::time_point last_time;
    double effective_mhz = 0.0;
    uint64_t last_interp = 0;
    double interp_pct = 0.0;    // cycles not yet running compiled code

    // Debugger
    Scheduler* scheduler = nullptr;
    IC_8088* cpu = nullptr;
    const MemoryView* mem = nullptr;
    IC_8237A* dma = nullptr;
    const IC_8259A* pic = nullptr;
    const IC_8253* pit = nullptr;
    bool* dbg_visible = nullptr;  // points to Renderer::dbg_visible_

    // Zydis disassembler (8086 real mode)
    ZydisDecoder decoder = {};
    ZydisFormatter formatter = {};

    // Disassembly view state (DOSBox-style: persistent top-of-window address,
    // scrolls forward when IP passes the midpoint).
    uint16_t view_cs = 0;
    uint16_t view_ip = 0;
    bool view_init = false;
    bool view_follow = true;   // true = auto-track CS:IP, false = free roam
    int cursor_line = 0;       // free-roam cursor position (disasm line index)
    char view_addr_buf[16] = "0000:0000";

    // Memory viewer
    bool mem_view_open = false;
    char mem_addr_buf[16] = "0000:0000";
    uint32_t mem_view_addr = 0;

    // System window
    bool system_open = true;
    std::string drive_a_path;
    std::string drive_b_path;
    std::string drive_a_loaded;  // path currently loaded in FDC drive 0
    std::string drive_b_loaded;  // path currently loaded in FDC drive 1
    int drop_target_drive = -1;  // -1=none, 0=A, 1=B (set by OLE drag tracking)
    float drive_a_screen_y = 0;  // screen Y of drive A row (for drop targeting)
    float drive_b_screen_y = 0;  // screen Y of drive B row
    ISA_FloppyController* fdc = nullptr;
    const ISA_CGA* cga = nullptr;
    const ISA_EGA* ega = nullptr;
    IC_8284A* clk_gen = nullptr;
    SystemInfo sys_info;

    // Dot-resolution canvas of the active texture-based rasterizer
    // (CGA 912x262, EGA 912x512). Sizes the CRT/bezel intermediates.
    int src_w = 0, src_h = 0;

    // Save/load state
    Renderer* renderer_owner = nullptr;  // for signaling load requests to main
    bool save_pending = false;
    bool was_running_before_save = false;

    // CGA debug window
    bool cga_debug_open = false;
    ImVec2 cga_pan = ImVec2(0, 0);
    float cga_zoom = 1.0f;

    // Monitor: composite-NTSC filter (CGA only). Reenigne's algorithm
    // (as in 86Box/PCem/DOSBox vid_cga_comp.c): the card side builds a
    // composite waveform from the digital RGBI dot stream via the
    // chroma multiplexer table; the monitor side demodulates it with
    // the decoder phase derived from the color-6 burst waveform.
    bool composite_mode = false;
    ComPtr<ID3D11Buffer> comp_table_buf;               // 1024 x int
    ComPtr<ID3D11ShaderResourceView> comp_table_srv;
    int comp_table[1024] = {};
    float comp_ri = 0, comp_rq = 0, comp_gi = 0, comp_gq = 0;
    float comp_bi = 0, comp_bq = 0;
    bool comp_grayscale = false;
    uint8_t comp_mode_cached = 0xFF;   // last mode reg the table was built for

    void update_composite_table(uint8_t cgamode);

    // Molly guard state for reset
    bool confirm_reset = false;

    // Breakpoint
    char brk_addr_buf[16] = "";
    static constexpr int MEM_ROWS = 16;
    static constexpr int MEM_COLS = 16;

    ~DxState() {
        // Drain the GPU before any D3D12 resource is final-released.
        wait_for_gpu();
        if (fence_event) CloseHandle(fence_event);
    }

    bool init(HWND hwnd, int w, int h, const ISA_MDA* mda_card);
    void render_display();
    void render_overlay();
    void render_debugger();
    void render_memory_viewer();
    void render_bus_analyzer();
    void render_system_window();
    void render_cga_debug();
    void present();
};

// Wrap EVERY D3D12 swap-chain back buffer so the D3D11 side can render to it,
// and make an RTV over each. FLIP_DISCARD rotates the buffer on every Present,
// so each one needs its own wrapper and view.
bool DxState::create_backbuffer_rtv() {
    D3D11_RESOURCE_FLAGS rf = {};
    rf.BindFlags = D3D11_BIND_RENDER_TARGET;

    for (UINT i = 0; i < kBackBufferCount; ++i) {
        ComPtr<ID3D12Resource> bb12;
        if (FAILED(swapChain->GetBuffer(i, IID_PPV_ARGS(&bb12)))) {
            spdlog::error("[Renderer] GetBuffer({}) failed", i);
            return false;
        }
        // InState is the state the resource is in RIGHT NOW, at wrap time --
        // a fresh/resized swap chain buffer is in PRESENT (== COMMON), not
        // RENDER_TARGET. OutState is what Release transitions it back to.
        // Acquire then does PRESENT->RENDER_TARGET via the RTV bind flag.
        if (FAILED(device11on12->CreateWrappedResource(
                bb12.Get(), &rf,
                D3D12_RESOURCE_STATE_PRESENT,
                D3D12_RESOURCE_STATE_PRESENT,
                IID_PPV_ARGS(&wrapped_bb[i])))) {
            spdlog::error("[Renderer] CreateWrappedResource({}) failed", i);
            return false;
        }
        if (FAILED(device->CreateRenderTargetView(wrapped_bb[i].Get(), nullptr,
                                                  &bb_rtv[i]))) {
            spdlog::error("[Renderer] CreateRenderTargetView({}) failed", i);
            return false;
        }
    }

    // Wrapped resources start out released (matching InState = PRESENT), so
    // begin_frame()'s acquire is a real PRESENT->RENDER_TARGET transition.
    frame_acquired = false;
    begin_frame();
    return true;
}

// Block until the GPU has finished everything submitted so far. Required
// before destroying resources the GPU may still be reading (swap chain
// buffers on resize) -- ID3D11DeviceContext::Flush only submits, never waits.
void DxState::wait_for_gpu() {
    if (!queue12 || !fence12 || !fence_event) return;
    const UINT64 target = ++fence_value;
    if (FAILED(queue12->Signal(fence12.Get(), target))) return;
    if (fence12->GetCompletedValue() < target) {
        if (SUCCEEDED(fence12->SetEventOnCompletion(target, fence_event)))
            WaitForSingleObject(fence_event, INFINITE);
    }
}

// Acquire the current back buffer for D3D11 use and point rtv at its view.
void DxState::begin_frame() {
    if (frame_acquired) return;
    frame_index = swapChain->GetCurrentBackBufferIndex();
    ID3D11Resource* res[] = { wrapped_bb[frame_index].Get() };
    device11on12->AcquireWrappedResources(res, 1);
    rtv = bb_rtv[frame_index];
    frame_acquired = true;
}

void DxState::release_backbuffer_rtv() {
    ctx->OMSetRenderTargets(0, nullptr, nullptr);

    // Give the currently acquired buffer back to D3D12 before tearing down.
    if (frame_acquired && wrapped_bb[frame_index]) {
        ID3D11Resource* res[] = { wrapped_bb[frame_index].Get() };
        device11on12->ReleaseWrappedResources(res, 1);
    }
    frame_acquired = false;

    // All views must go before the wrapped resources (deferred destruction
    // then needs a Flush to actually release the D3D12 buffers).
    rtv.Reset();
    for (UINT i = 0; i < kBackBufferCount; ++i) bb_rtv[i].Reset();
    for (UINT i = 0; i < kBackBufferCount; ++i) wrapped_bb[i].Reset();

    // Submit the deferred destructions, then WAIT: the underlying D3D12 buffers
    // must not be final-released while frames referencing them are in flight.
    ctx->Flush();
    wait_for_gpu();
}

bool DxState::init(HWND hw, int w, int h, const ISA_MDA* mda_card) {
    hwnd = hw; winW = w; winH = h;
    cellW = (float)w / MDA_COLS;
    cellH = (float)h / MDA_ROWS;

    // --- Debug layers (must be enabled BEFORE device creation) ---
    // Temporary: set BENCH_D3D_DEBUG to 0 to turn off once 11on12 is stable.
#define BENCH_D3D_DEBUG 0
    // GPU-based validation patches every shader and can push time-to-first-frame
    // into the minutes. Only worth it for chasing a specific GPU-side bug.
#define BENCH_D3D_GPU_VALIDATION 0
#if BENCH_D3D_DEBUG
    {
        ComPtr<ID3D12Debug> dbg12;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg12)))) {
            dbg12->EnableDebugLayer();
#if BENCH_D3D_GPU_VALIDATION
            ComPtr<ID3D12Debug1> dbg12_1;
            if (SUCCEEDED(dbg12.As(&dbg12_1)))
                dbg12_1->SetEnableGPUBasedValidation(TRUE);
            spdlog::info("[Renderer] D3D12 debug layer + GPU validation ON");
#else
            spdlog::info("[Renderer] D3D12 debug layer ON");
#endif
        } else {
            spdlog::warn("[Renderer] D3D12 debug layer unavailable "
                         "(install Graphics Tools optional feature)");
        }
    }
#endif

    // --- D3D12 device + queue (the real device) ---
    // Highest feature level the hardware supports, best first.
    static const D3D_FEATURE_LEVEL kLevels[] = {
        D3D_FEATURE_LEVEL_12_2,
        D3D_FEATURE_LEVEL_12_1,
        D3D_FEATURE_LEVEL_12_0,
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };
    D3D_FEATURE_LEVEL got12 = D3D_FEATURE_LEVEL_11_0;
    for (D3D_FEATURE_LEVEL want : kLevels) {
        if (SUCCEEDED(D3D12CreateDevice(nullptr, want, IID_PPV_ARGS(&device12)))) {
            got12 = want;
            break;
        }
    }
    if (!device12) {
        spdlog::error("[Renderer] D3D12CreateDevice failed");
        return false;
    }

    {
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5 = {};
        HRESULT hr5 = device12->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof(o5));
        spdlog::info("[Renderer] D3D12 feature level {:X}.{:X}, raytracing tier {}",
                     (unsigned(got12) >> 12) & 0xF, (unsigned(got12) >> 8) & 0xF,
                     SUCCEEDED(hr5) ? (unsigned)o5.RaytracingTier : 0u);
    }

#if BENCH_D3D_DEBUG
    // Break into the debugger at the exact call that errors, instead of
    // surfacing later as "Removing Device" / access violation.
    // NOT on WARNING: D3D11On12 internally creates buffers with an initial
    // state D3D12 ignores, which warns every time and is not actionable.
    {
        ComPtr<ID3D12InfoQueue> iq12;
        if (SUCCEEDED(device12.As(&iq12))) {
            iq12->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
            iq12->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);

            // Silence known-benign messages produced by the 11on12 layer.
            // Our passes are fullscreen blits with no depth buffer by design.
            D3D12_MESSAGE_ID deny[] = {
                D3D12_MESSAGE_ID_CREATERESOURCE_STATE_IGNORED,
                D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_DEPTHSTENCILVIEW_NOT_SET,
            };
            D3D12_INFO_QUEUE_FILTER filter = {};
            filter.DenyList.NumIDs = _countof(deny);
            filter.DenyList.pIDList = deny;
            iq12->AddStorageFilterEntries(&filter);

            spdlog::info("[Renderer] D3D12 info queue break-on-error ON");
        }
    }
#endif

    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    if (FAILED(device12->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue12)))) {
        spdlog::error("[Renderer] CreateCommandQueue failed");
        return false;
    }

    // Fence used to drain the queue before releasing swap chain buffers.
    if (FAILED(device12->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                     IID_PPV_ARGS(&fence12)))) {
        spdlog::error("[Renderer] CreateFence failed");
        return false;
    }
    fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!fence_event) {
        spdlog::error("[Renderer] CreateEvent failed");
        return false;
    }

    // --- D3D11 device as a mapping layer on top of D3D12 ---
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if BENCH_D3D_DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    static const D3D_FEATURE_LEVEL k11Levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };
    D3D_FEATURE_LEVEL got11 = D3D_FEATURE_LEVEL_11_0;
    IUnknown* queues[] = { queue12.Get() };
    HRESULT hr11 = D3D11On12CreateDevice(device12.Get(), flags,
                                         k11Levels, _countof(k11Levels),
                                         queues, 1, 0, &device, &ctx, &got11);
#if BENCH_D3D_DEBUG
    if (FAILED(hr11)) {
        // Debug layer missing -> retry without it rather than failing to start.
        spdlog::warn("[Renderer] D3D11 debug layer unavailable (0x{:08X}), retrying",
                     (unsigned)hr11);
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr11 = D3D11On12CreateDevice(device12.Get(), flags,
                                     k11Levels, _countof(k11Levels),
                                     queues, 1, 0, &device, &ctx, &got11);
    }
#endif
    if (FAILED(hr11)) {
        spdlog::error("[Renderer] D3D11On12CreateDevice failed: 0x{:08X}",
                      (unsigned)hr11);
        return false;
    }
    device.As(&device11on12);
    spdlog::info("[Renderer] D3D11On12 device at feature level {:X}.{:X}",
                 (unsigned(got11) >> 12) & 0xF, (unsigned(got11) >> 8) & 0xF);

#if BENCH_D3D_DEBUG
    {
        ComPtr<ID3D11InfoQueue> iq11;
        if (SUCCEEDED(device.As(&iq11))) {
            iq11->SetBreakOnSeverity(D3D11_MESSAGE_SEVERITY_CORRUPTION, TRUE);
            iq11->SetBreakOnSeverity(D3D11_MESSAGE_SEVERITY_ERROR, TRUE);
            spdlog::info("[Renderer] D3D11 info queue break-on-error ON");
        }
    }
#endif

    ComPtr<IDXGIDevice1> dxgiDevice;
    device.As(&dxgiDevice);
    ComPtr<IDXGIAdapter> adapter;
    dxgiDevice->GetAdapter(&adapter);
    ComPtr<IDXGIFactory2> factory;
    adapter->GetParent(IID_PPV_ARGS(&factory));

    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = w; scd.Height = h;
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = kBackBufferCount;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    // Swap chain is owned by the D3D12 queue, not the D3D11 device.
    ComPtr<IDXGISwapChain1> sc1;
    if (FAILED(factory->CreateSwapChainForHwnd(queue12.Get(), hwnd, &scd,
                                               nullptr, nullptr, &sc1))) {
        spdlog::error("[Renderer] CreateSwapChainForHwnd failed");
        return false;
    }
    if (FAILED(sc1.As(&swapChain))) {
        spdlog::error("[Renderer] IDXGISwapChain3 query failed");
        return false;
    }
    // Alt+Enter is handled by us (borderless fullscreen), not DXGI's
    // exclusive-mode transition.
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    // RTV for ImGui (it renders via DX11 directly, not D2D).
    if (!create_backbuffer_rtv()) return false;

    // D2D/DWrite now owned by MdaRasterizer (not created here).

    // Initialize active rasterizer
    RenderContext rc_init = { device.Get(), ctx.Get(), winW, winH, cellW, cellH };
    if (rasterizer)
        rasterizer->init(rc_init);

    // Fullscreen blit shaders (for texture-based rasterizers)
    {
        static const char blit_hlsl[] = R"(
            cbuffer BlitCB : register(b0) {
                float4 uv_rect;  // (u0, v0, u1, v1) source rect in texture
                float4 params;   // x=composite, y=tex_w, z=tex_h, w=grayscale decode
                float4 comp0;    // video_ri, video_rq, video_gi, video_gq
                float4 comp1;    // video_bi, video_bq, sharpness, unused
                float4 crt0;     // x=pass mode (2=CRT), y/z=viewport w/h, w=mask scale
            };
            struct VS_OUT { float4 pos : SV_Position; float2 uv : TEXCOORD; };
            VS_OUT VS(uint id : SV_VertexID) {
                VS_OUT o;
                float2 t = float2((id << 1) & 2, id & 2);  // 0..1 fullscreen
                o.uv = uv_rect.xy + t * (uv_rect.zw - uv_rect.xy);
                o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
                return o;
            }
            Texture2D tex : register(t0);
            SamplerState samp : register(s0);

            // ----- Composite NTSC monitor (reenigne's algorithm) -------
            // Faithful port of vid_cga_comp.c (86Box/PCem/DOSBox).
            //
            // Card side: the CGA's chroma multiplexer output for the
            // transition from dot color L to dot color R at carrier
            // phase (x & 3) is precomputed on the CPU into a 1024-entry
            // table (comp_table[(L<<6)|(R<<2)|phase]), already scaled by
            // monitor contrast/brightness.  One composite sample per
            // 14.318 MHz dot; 912 dots/line = 228 color cycles exactly,
            // and the active area starts on a 4-dot boundary, so the
            // absolute dot x carries the correct carrier phase.
            //
            // Monitor side: comb-style FIR separates chroma (ap/bp) from
            // luma, then I/Q demodulation by quadrant rotation.  The
            // video_ri..video_bq coefficients (comp0/comp1) fold in the
            // YIQ->RGB matrix, saturation, and the decoder phase derived
            // from the color-6 burst waveform in the table itself.
            Buffer<int> comp_table : register(t1);
            Texture2D<uint> idx_tex : register(t2);

            int comp_sample(int x, int y, int w) {
                uint l = idx_tex.Load(int3(clamp(x,     0, w - 1), y, 0));
                uint r = idx_tex.Load(int3(clamp(x + 1, 0, w - 1), y, 0));
                return comp_table[(l << 6) | (r << 2) | (x & 3)];
            }

            float4 PS_composite(VS_OUT pin) {
                int w = (int)params.y;
                int h = (int)params.z;
                int x = clamp((int)(pin.uv.x * params.y), 0, w - 1);
                int y = clamp((int)(pin.uv.y * params.z), 0, h - 1);

                // Composite samples s[k] at dot x + k - 5.
                float s[11];
                [unroll] for (int k = 0; k < 11; k++)
                    s[k] = (float)comp_sample(x + k - 5, y, w);

                float sharp = comp1.z;
                float3 rgb;

                if (params.w > 0.5) {
                    // Luma-only decode: BW bit set, or hires text with
                    // black border (no burst -> monitor drops color).
                    float c = 16.0 * s[5];
                    float d = 8.0 * (s[4] + s[6]);
                    float lum = (c + d) * 256.0 + sharp * (c - d);
                    float g = saturate(lum * (1.0 / 2088960.0));
                    rgb = float3(g, g, g);
                } else {
                    // Chroma bandpass at x-1, x, x+1:
                    //   ap[n] = s[n-4] - 2(s[n-2] - s[n] + s[n+2]) + s[n+4]
                    //   bp[n] = 2(s[n-3] - s[n-1] + s[n+1] - s[n+3])
                    float ap_m = s[0] - 2.0*(s[2] - s[4] + s[6]) + s[8];
                    float ap_0 = s[1] - 2.0*(s[3] - s[5] + s[7]) + s[9];
                    float ap_p = s[2] - 2.0*(s[4] - s[6] + s[8]) + s[10];
                    float bp_0 = 2.0*(s[2] - s[4] + s[6] - s[8]);

                    // Luma = 8*sample - chroma.
                    float lm = 8.0*s[4] - ap_m;
                    float l0 = 8.0*s[5] - ap_0;
                    float lp = 8.0*s[6] - ap_p;
                    float c = 2.0*l0;
                    float d = lm + lp;
                    float lum = (c + d) * 256.0 + sharp * (c - d);

                    // I/Q demodulation: rotate by carrier phase quadrant.
                    float I, Q;
                    int ph = x & 3;
                    if      (ph == 0) { I =  ap_0; Q =  bp_0; }
                    else if (ph == 1) { I = -bp_0; Q =  ap_0; }
                    else if (ph == 2) { I = -ap_0; Q = -bp_0; }
                    else              { I =  bp_0; Q = -ap_0; }

                    rgb = saturate(float3(
                        lum + comp0.x*I + comp0.y*Q,
                        lum + comp0.z*I + comp0.w*Q,
                        lum + comp1.x*I + comp1.y*Q) * (1.0 / 2088960.0));
                }
                return float4(rgb, 1);
            }

            // ----- CRT scaler ------------------------------------------
            // Physically-motivated CRT model, computed in linear light:
            //
            //  * Horizontal: the electron beam is a gaussian spot moving
            //    across the line -- 5-tap gaussian in source dots.
            //  * Vertical: each scanline is a gaussian beam profile whose
            //    width grows with brightness (bright lines bloom, dark
            //    lines show wider gaps) -- the Lottes beam model.
            //  * Aperture grille: RGB phosphor stripes in physical output
            //    pixels. mask scale (crt0.w) is chosen CPU-side from the
            //    actual viewport height so triads stay ~1/360 of screen
            //    height: 1px stripes at 1080p, 2px at 4K UHD.
            //
            // Source is the decoded dot-resolution image (composite or
            // RGBI), so scanline geometry is exact: 200 visible lines.
            // comp1.w != 0 signals the source is the LINEAR persistence
            // buffer (already light-linear); otherwise it is gamma-encoded.
            float3 crt_fetch(float2 uv) {
                float3 c = tex.SampleLevel(samp, uv, 0).rgb;
                if (comp1.w > 0.5) return c;
                return c * c;  // approximate CRT gamma 2.2 with 2.0 (fast, stable)
            }

            // Gaussian-filtered beam color at line center yline (texels),
            // horizontal beam center src_x (dots).
            float3 crt_hbeam(float src_x, float yline) {
                float v = yline / params.z;
                float xf = floor(src_x - 0.5);
                float3 acc = float3(0, 0, 0);
                float wsum = 0.0;
                [unroll] for (int k = -2; k <= 2; k++) {
                    float xc = xf + k + 0.5;             // tap dot center
                    float d = xc - src_x;                // dots from beam center
                    float w = exp(-d * d * (1.0 / (2.0 * 0.55 * 0.55)));
                    acc += crt_fetch(float2(xc / params.y, v)) * w;
                    wsum += w;
                }
                return acc / wsum;
            }

            float4 PS_crt(VS_OUT pin) {
                float2 src = pin.uv * float2(params.y, params.z);  // dots, lines

                // Two nearest scanlines.
                float ly = src.y - 0.5;
                float l0 = floor(ly);
                float f0 = ly - l0;          // distance from line l0 center

                float3 c0 = crt_hbeam(src.x, l0 + 0.5);
                float3 c1 = crt_hbeam(src.x, l0 + 1.5);

                // Beam profile: gaussian, width scales with line luminance.
                float lum0 = dot(c0, float3(0.299, 0.587, 0.114));
                float lum1 = dot(c1, float3(0.299, 0.587, 0.114));
                float s0 = lerp(0.30, 0.45, saturate(lum0));
                float s1 = lerp(0.30, 0.45, saturate(lum1));
                float w0 = exp(-f0 * f0 / (2.0 * s0 * s0));
                float f1 = 1.0 - f0;
                float w1 = exp(-f1 * f1 / (2.0 * s1 * s1));

                float3 col = c0 * w0 + c1 * w1;

                // mask_scale < 0 is the bezel signal: emit the CLEAN beam-
                // scanned image (beam spot + scanline profile only). The
                // aperture grille is a property of the physical glass, so
                // the bezel composite applies it in screen space, after the
                // warp -- not baked into this source and then resampled.
                if (crt0.w < 0.0)
                    return float4(sqrt(saturate(col)), 1);

                // Aperture grille (RGB stripes) in physical pixels.
                float mscale = max(crt0.w, 1.0);
                uint stripe = (uint)floor(pin.pos.x / mscale) % 3u;
                const float ml = 0.45;  // off-phosphor leakage
                float3 mask = (stripe == 0u) ? float3(1, ml, ml)
                            : (stripe == 1u) ? float3(ml, 1, ml)
                                             : float3(ml, ml, 1);
                // Normalize mask+scanline energy loss (keeps APL close to
                // the unfiltered image without clipping whites too hard).
                col *= mask * (3.0 / (1.0 + 2.0 * ml)) * 1.10;

                return float4(sqrt(saturate(col)), 1);  // back to gamma
            }

            float4 PS(VS_OUT i) : SV_Target {
                if (crt0.x > 1.5) return PS_crt(i);
                if (params.x > 0.5) return PS_composite(i);
                return tex.Sample(samp, i.uv);
            }

            // ----- P22 phosphor persistence ---------------------------
            // The beam excites each dot once per field; the phosphor then
            // decays. Screen light is the sum of the fresh excitation and
            // what remains of previous fields. This is the TEMPORAL half
            // of the beam model (the spatial half is PS_crt above), and
            // it is what keeps single-field events -- the BIOS blanking a
            // scroll, blink attributes, a mode-change gap -- from hitting
            // as hard-edged strobes the way a sample-and-hold LCD shows
            // them.
            //
            // P22 components decay at different rates, which is why CRT
            // motion trails tint: blue (ZnS:Ag) is fastest, green
            // (ZnS:Cu,Au,Al) slowest, red (Y2O2S:Eu) in between. Times to
            // 10% are sub-millisecond to a few ms; the persistence that
            // actually reaches the eye is the long tail of the decay.
            // crt0.y = frame dt in seconds, crt0.z = persistence scale.
            Texture2D prev_tex : register(t1);
            float4 PS_phosphor(VS_OUT i) : SV_Target {
                // Fresh excitation arrives gamma-encoded; the persistence
                // buffer holds LINEAR light (decay is multiplicative, and
                // the float target keeps the tail from quantizing away).
                float3 fresh = tex.SampleLevel(samp, i.uv, 0).rgb;
                fresh *= fresh;  // to linear light (gamma 2.0 approx)
                float3 prev = prev_tex.SampleLevel(samp, i.uv, 0).rgb;
                // Per-component decay constants (seconds to 1/e).
                const float3 tau = float3(0.0022, 0.0038, 0.0011);
                float3 k = exp(-crt0.y / (tau * max(crt0.z, 0.001)));
                // Excitation is instantaneous vs the field period, so the
                // new field's light replaces the decayed remainder where
                // it is brighter, and the tail shows through where it is not.
                return float4(max(fresh, prev * k), 1);
            }
        )";
        ComPtr<ID3DBlob> vs_blob, ps_blob, err;
        D3DCompile(blit_hlsl, sizeof(blit_hlsl), "blit_vs", nullptr, nullptr,
                   "VS", "vs_5_0", 0, 0, &vs_blob, &err);
        D3DCompile(blit_hlsl, sizeof(blit_hlsl), "blit_ps", nullptr, nullptr,
                   "PS", "ps_5_0", 0, 0, &ps_blob, &err);
        if (vs_blob) device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &blit_vs);
        if (ps_blob) device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &blit_ps);
        {
            ComPtr<ID3DBlob> ph_blob, ph_err;
            D3DCompile(blit_hlsl, sizeof(blit_hlsl), "phos_ps", nullptr, nullptr,
                       "PS_phosphor", "ps_5_0", 0, 0, &ph_blob, &ph_err);
            if (ph_err)
                spdlog::error("[CRT] phosphor shader: {}", (char*)ph_err->GetBufferPointer());
            if (ph_blob)
                device->CreatePixelShader(ph_blob->GetBufferPointer(),
                                          ph_blob->GetBufferSize(), nullptr, &phos_ps);
        }

        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        device->CreateSamplerState(&sd, &blit_sampler);

        // Constant buffer: uv_rect + params + comp0 + comp1 + crt0
        D3D11_BUFFER_DESC cbd = {};
        cbd.ByteWidth = 80;  // 5 x float4
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&cbd, nullptr, &blit_cb);

        // Composite table buffer (1024 x int, rebuilt on mode change)
        D3D11_BUFFER_DESC tbd = {};
        tbd.ByteWidth = 1024 * sizeof(int);
        tbd.Usage = D3D11_USAGE_DYNAMIC;
        tbd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        tbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&tbd, nullptr, &comp_table_buf);

        D3D11_SHADER_RESOURCE_VIEW_DESC tsrv = {};
        tsrv.Format = DXGI_FORMAT_R32_SINT;
        tsrv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        tsrv.Buffer.NumElements = 1024;
        device->CreateShaderResourceView(comp_table_buf.Get(), &tsrv, &comp_table_srv);

        // CRT scaler intermediate RT (decoded source at dot resolution,
        // sized for the active rasterizer's canvas)
        src_w = (rasterizer && rasterizer->out_width()) ? rasterizer->out_width()
                                                        : CgaRasterizer::OUT_W;
        src_h = (rasterizer && rasterizer->out_height()) ? rasterizer->out_height()
                                                         : CgaRasterizer::OUT_H;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = src_w;
        td.Height = src_h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        device->CreateTexture2D(&td, nullptr, &crt_src_tex);
        device->CreateRenderTargetView(crt_src_tex.Get(), nullptr, &crt_src_rtv);
        device->CreateShaderResourceView(crt_src_tex.Get(), nullptr, &crt_src_srv);

        // Phosphor persistence ping-pong. Float format: decay is
        // multiplicative and 8-bit would quantize the tail to nothing.
        D3D11_TEXTURE2D_DESC pd = td;
        pd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        for (int i = 0; i < 2; ++i) {
            device->CreateTexture2D(&pd, nullptr, &phos_tex[i]);
            device->CreateRenderTargetView(phos_tex[i].Get(), nullptr, &phos_rtv[i]);
            device->CreateShaderResourceView(phos_tex[i].Get(), nullptr, &phos_srv[i]);
        }
    }

    // Bezel monitor composite: tube RT (mipped), shader, samplers, bake pack.
    {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = TUBE_W;
        td.Height = TUBE_H;
        td.MipLevels = 0;  // full chain
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        device->CreateTexture2D(&td, nullptr, &tube_tex);
        D3D11_RENDER_TARGET_VIEW_DESC rtd = {};
        rtd.Format = td.Format;
        rtd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        device->CreateRenderTargetView(tube_tex.Get(), &rtd, &tube_rtv);
        device->CreateShaderResourceView(tube_tex.Get(), nullptr, &tube_srv);

        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        device->CreateSamplerState(&sd, &bezel_samp_lin);

        // HV droop: 1x1 staging ring for beam-current readback.
        D3D11_TEXTURE2D_DESC bsd = {};
        bsd.Width = 1;
        bsd.Height = 1;
        bsd.MipLevels = 1;
        bsd.ArraySize = 1;
        bsd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        bsd.SampleDesc.Count = 1;
        bsd.Usage = D3D11_USAGE_STAGING;
        bsd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& t : beam_ring)
            device->CreateTexture2D(&bsd, nullptr, &t);

        // Composite shader: exact port of the tuner's moment-transport model.
        static const char bezel_hlsl[] = R"(
            cbuffer BezelCB : register(b0) {
                float4 uv_rect;  // VS compatibility (0,0,1,1)
                float4 geo;      // hsize, vsize, hpos, vpos
                float4 vid;      // brightness, contrast, screen_gain, bench_light
                float4 win;      // screen-UV visible window u0,u1,v0,v1 (v up)
                float4 misc;     // glow_gain, power, tube_w, tube_h
                float4 mask;     // triad_pitch_px, emission, mask_enable, v_roll
            };
            struct VS_OUT { float4 pos : SV_Position; float2 uv : TEXCOORD; };
            VS_OUT VS(uint id : SV_VertexID) {
                VS_OUT o;
                float2 t = float2((id << 1) & 2, id & 2);
                o.uv = uv_rect.xy + t * (uv_rect.zw - uv_rect.xy);
                o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
                return o;
            }
            Texture2D plate : register(t0);
            Texture2D led   : register(t1);
            Texture2D<float4> warp  : register(t2);
            Texture2D<float4> dmean : register(t3);
            Texture2D<float4> dcov  : register(t4);
            Texture2D<float4> dw    : register(t5);
            Texture2D<float4> gmean : register(t6);
            Texture2D<float4> gcov  : register(t7);
            Texture2D<float4> gw    : register(t8);
            Texture2D tube : register(t9);
            SamplerState sPoint : register(s0);
            SamplerState sLin   : register(s1);

            float3 lin3(float3 c) { return pow(max(c, 0.0), 2.2); }
            float2 fbmap(float u, float v) {
                float xf = ((u - win.x) / (win.y - win.x) - 0.5 - geo.z) / geo.x + 0.5;
                float yf = ((win.w - v) / (win.w - win.z) - 0.5 - geo.w) / geo.y + 0.5;
                return float2(xf, yf);
            }
            float3 shade(float3 content) { return (content * vid.y + vid.x) * vid.z; }

            // Phosphor mask, locked to the PHYSICAL output-pixel grid
            // (SV_Position) so there is no arbitrary-width tiling to beat
            // against the panel grid and produce moire/rainbows.
            // mask.x = scale (physical px per mask cell, >=1);
            // mask.z selects the pattern:
            //   1 = cgwg magenta/green aperture grille (5153-era look):
            //       even columns magenta (R+B), odd green.
            //   2 = RGB triad stripes (5154 ECD look). Deliberately NOT
            //       the row-staggered VGA shadow mask: the tube holds
            //       baked scanlines (~5px pitch after the warp resample)
            //       and any mask with vertical structure at a similar
            //       period beats against them into moire. A real 5154's
            //       triads are several times finer than a scanline;
            //       stripes are the finest beat-free equivalent here.
            // Both patterns have no row structure, stay orthogonal to
            // the scanline profile, and normalize their own average
            // energy so APL matches the unmasked image.
            float3 aperture(float3 col, float2 screen_px) {
                const float ml = 0.45;
                if (mask.z > 1.5) {
                    uint stripe = (uint)floor(screen_px.x / max(mask.x, 1.0)) % 3u;
                    float3 m = (stripe == 0u) ? float3(1.0, ml, ml)
                             : (stripe == 1u) ? float3(ml, 1.0, ml)
                                              : float3(ml, ml, 1.0);
                    // per-channel average over the 3-cell period = (1+2ml)/3
                    return col * m * (3.0 / (1.0 + 2.0 * ml));
                }
                uint cell = (uint)floor(screen_px.x / max(mask.x, 1.0)) & 1u;
                // magenta = (1, ml, 1), green = (ml, 1, ml)
                float3 m2 = (cell == 0u) ? float3(1.0, ml, 1.0)
                                         : float3(ml, 1.0, ml);
                // per-channel average over the 2-cell period = (1+ml)/2
                return col * m2 * (2.0 / (1.0 + ml));
            }

            // Per-lobe measured transport: mean footprint + covariance ->
            // 5-tap anisotropic gather over the live tube, times baked weight.
            float3 lobe(Texture2D<float4> tmean, Texture2D<float4> tcov,
                        Texture2D<float4> tw, float2 uv) {
                float4 m = tmean.SampleLevel(sPoint, uv, 0);
                if (m.z < 0.5) return float3(0, 0, 0);
                float4 C = tcov.SampleLevel(sPoint, uv, 0);
                float jx = 1.0 / ((win.y - win.x) * geo.x);
                float jy = 1.0 / ((win.w - win.z) * geo.y);
                float cuu = C.x * jx * jx, cvv = C.y * jy * jy, cuv = C.z * jx * jy;
                float tr = cuu + cvv, df = cuu - cvv;
                float disc = sqrt(df * df * 0.25 + cuv * cuv);
                float l1 = max(tr * 0.5 + disc, 1e-12);
                float l2 = max(tr * 0.5 - disc, 1e-12);
                float2 ax = (abs(cuv) > 1e-12) ? normalize(float2(cuv, l1 - cuu))
                          : ((cuu >= cvv) ? float2(1, 0) : float2(0, 1));
                float sMaj = sqrt(l1), sMin = sqrt(l2);
                float2 fb0 = fbmap(m.x, m.y);
                float px = sMin * length(float2(misc.z, misc.w) * ax.yx);
                float lod = clamp(log2(max(px, 1.0)), 0.0, 11.0);
                const float W[5] = { 0.13, 0.23, 0.28, 0.23, 0.13 };
                const float T[5] = { -1.6, -0.8, 0.0, 0.8, 1.6 };
                float3 acc = float3(0, 0, 0);
                [unroll] for (int i = 0; i < 5; i++) {
                    float2 f2 = fb0 + ax * sMaj * T[i];
                    float3 ct = float3(0, 0, 0);
                    // mask.w = vertical roll (monitor V-hold phase error):
                    // the scan is a cylinder, so the content wraps.
                    if (all(f2 >= 0.0) && all(f2 <= 1.0))
                        ct = lin3(tube.SampleLevel(sLin,
                                float2(f2.x, frac(f2.y + mask.w)), lod).rgb);
                    acc += ct * W[i];
                }
                return tw.SampleLevel(sPoint, uv, 0).rgb * shade(acc);
            }

            float4 PS(VS_OUT i) : SV_Target {
                float2 uv = i.uv;
                float4 w = warp.SampleLevel(sPoint, uv, 0);
                // additive layers: studio plate rides bench light; the LED's
                // own emission only obeys the power switch
                float3 c = lin3(plate.Sample(sLin, uv).rgb) * vid.w
                         + lin3(led.Sample(sLin, uv).rgb) * misc.y;
                if (w.z > 0.5) {
                    float2 fb = fbmap(w.x, w.y);
                    float3 content = float3(0, 0, 0);
                    if (all(fb >= 0.0) && all(fb <= 1.0))
                        content = lin3(tube.SampleLevel(sLin,
                                float2(fb.x, frac(fb.y + mask.w)), 0).rgb);
                    content = shade(content);
                    // phosphor mask on the glass, in screen space
                    if (mask.z > 0.5)
                        content = aperture(content, i.pos.xy);
                    // mask.y = cathode emission: tube light needs both the
                    // power switch (misc.y, gates EHT) and a hot cathode.
                    c += content * misc.y * mask.y;
                } else {
                    c += (lobe(dmean, dcov, dw, uv) + lobe(gmean, gcov, gw, uv))
                         * misc.x * misc.y * mask.y;
                }
                return float4(pow(max(c, 0.0), 1.0 / 2.2), 1);
            }
        )";
        ComPtr<ID3DBlob> vs_blob, ps_blob, err;
        D3DCompile(bezel_hlsl, sizeof(bezel_hlsl), "bezel_ps", nullptr, nullptr,
                   "PS", "ps_5_0", 0, 0, &ps_blob, &err);
        if (err) spdlog::warn("[Bezel] shader: {}", (const char*)err->GetBufferPointer());
        if (ps_blob)
            device->CreatePixelShader(ps_blob->GetBufferPointer(),
                                      ps_blob->GetBufferSize(), nullptr, &bezel_ps);

        D3D11_BUFFER_DESC cbd = {};
        cbd.ByteWidth = 96;  // 6 x float4
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&cbd, nullptr, &bezel_cb);

        bezel_loaded = load_bezel_pack("assets/crt_composite/bezel_pack.bin");
        if (!bezel_loaded)
            spdlog::info("[Bezel] pack not found; bezel mode unavailable");
    }

    // ImGui -- scale font + style for high-DPI.
    // Load the font at the scaled pixel size (not FontGlobalScale, which
    // just stretches the already-rasterized atlas and looks blurry).
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();

    float dpi_scale = static_cast<float>(GetDpiForWindow(hwnd)) / 96.0f;
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\consola.ttf", 14.0f * dpi_scale);
    ImGui::GetStyle().ScaleAllSizes(dpi_scale);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(device.Get(), ctx.Get());

    last_time = std::chrono::steady_clock::now();

    // Zydis: 8086 real mode disassembler
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_REAL_16, ZYDIS_STACK_WIDTH_16);
    ZydisFormatterInit(&formatter, ZYDIS_FORMATTER_STYLE_INTEL);

    // PCB board view
    if (!board_view.init(device.Get(), "assets/board_traces.json"))
        return false;

    return true;
}

// Load the Cycles-baked composite maps (see scratch/webtune/pack_dx.py).
// 'CRTB' v3: compressed RGBA16 textures (see display/bezel_codec.h).
bool DxState::load_bezel_pack(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    char magic[4];
    uint32_t version = 0, ntex = 0;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "CRTB", 4) != 0 ||
        fread(&version, 4, 1, f) != 1 || version != 3 ||
        fread(&ntex, 4, 1, f) != 1 || ntex != 9) {
        spdlog::warn("[Bezel] bad pack header in {}", path);
        fclose(f);
        return false;
    }
    // pack order matches shader registers t0..t8
    static const char* expect[9] = { "plate", "led", "warp",
        "diff_mean", "diff_cov", "diff_w", "gloss_mean", "gloss_cov", "gloss_w" };
    struct Packed {
        uint32_t w, h;
        DXGI_FORMAT fmt;
        std::future<std::vector<uint16_t>> pixels;
    };
    std::vector<Packed> packs;
    for (uint32_t i = 0; i < ntex; i++) {
        char name[17] = {};
        uint32_t w = 0, h = 0, fmt = 0, bytes = 0;
        if (fread(name, 1, 16, f) != 16 || fread(&w, 4, 1, f) != 1 ||
            fread(&h, 4, 1, f) != 1 || fread(&fmt, 4, 1, f) != 1 ||
            fread(&bytes, 4, 1, f) != 1) { fclose(f); return false; }
        if (strcmp(name, expect[i]) != 0) {
            spdlog::warn("[Bezel] unexpected texture '{}' (wanted '{}')", name, expect[i]);
            fclose(f); return false;
        }
        // 10 = RGBA16_FLOAT, 11 = RGBA16_UNORM; both 8 bytes per pixel
        if ((fmt != DXGI_FORMAT_R16G16B16A16_FLOAT && fmt != DXGI_FORMAT_R16G16B16A16_UNORM) ||
            w == 0 || h == 0 || w > 16384 || h > 16384 ||
            bytes > uint64_t(w) * h * 8 + (1u << 20)) {
            spdlog::warn("[Bezel] bad texture header for '{}'", name);
            fclose(f); return false;
        }
        std::vector<uint8_t> data(bytes);
        if (fread(data.data(), 1, bytes, f) != bytes) { fclose(f); return false; }
        // Unpack textures in parallel; the big plates dominate the load time.
        packs.push_back({ w, h, DXGI_FORMAT(fmt),
            std::async(std::launch::async, [data = std::move(data), w, h] {
                return bezel::decode_rgba16(data, w, h);
            }) });
    }
    fclose(f);

    for (uint32_t i = 0; i < ntex; i++) {
        Packed& p = packs[i];
        const std::vector<uint16_t> pixels = p.pixels.get();
        if (pixels.empty()) {
            spdlog::warn("[Bezel] could not unpack texture '{}'", expect[i]);
            return false;
        }
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = p.w; td.Height = p.h;
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = p.fmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd = { pixels.data(), p.w * 8, 0 };
        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(device->CreateTexture2D(&td, &sd, &tex))) return false;
        device->CreateShaderResourceView(tex.Get(), nullptr, &bezel_srv[i]);
    }
    spdlog::info("[Bezel] loaded {} ({} textures)", path, ntex);
    return true;
}

void DxState::render_display() {
    if (!rasterizer) return;

    RenderContext rc = { device.Get(), ctx.Get(), winW, winH, cellW, cellH };
    rasterizer->render(rc);

    if (!rasterizer->uses_d2d()) {
        // Texture-based rasterizer (CGA): blit output texture to swap chain
        auto* srv = rasterizer->output_srv();
        if (srv && blit_vs && blit_ps) {
            // Clear the back buffer
            float clear[] = { 0, 0, 0, 1 };
            ctx->ClearRenderTargetView(rtv.Get(), clear);

            // Composite is monitor-side but decodes from the card's
            // digital RGBI dot stream.  Rebuild the composite table
            // when the CGA mode/color registers change.
            bool composite_on = cga && composite_mode && rasterizer->index_srv();
            if (composite_on) {
                uint8_t m = cga->mode_register();
                if (m != comp_mode_cached) {
                    comp_mode_cached = m;
                    update_composite_table(m);
                    D3D11_MAPPED_SUBRESOURCE mt;
                    ctx->Map(comp_table_buf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mt);
                    memcpy(mt.pData, comp_table, sizeof(comp_table));
                    ctx->Unmap(comp_table_buf.Get(), 0);
                }
            }

            // Aspect-correct destination viewport: the CGA active area is
            // a 4:3 picture on the monitor. Letterbox/pillarbox to fit.
            float dst_w = (float)winW, dst_h = (float)winH;
            if (dst_w / dst_h > 4.0f / 3.0f) dst_w = dst_h * (4.0f / 3.0f);
            else                             dst_h = dst_w * (3.0f / 4.0f);
            D3D11_VIEWPORT dst_vp = {
                ((float)winW - dst_w) * 0.5f, ((float)winH - dst_h) * 0.5f,
                dst_w, dst_h, 0, 1
            };

            bool crt_on = crt_scaler && crt_src_rtv;
            // Bezel monitor: fullscreen (Alt+Enter) ONLY.
            bool bezel_on = fullscreen && bezel_mode && bezel_loaded &&
                            bezel_ps && crt_src_rtv;
            // Mask scale: keep phosphor triads ~1/360 of picture height.
            // 1px stripes up to 1080p-class, 2px at 1440p, 3px at 4K UHD.
            float mask_scale = (std::max)(1.0f, std::floor(dst_h / 1080.0f + 0.5f));

            auto uv = rasterizer->output_uv_rect();

            // Common pipeline state
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->IASetInputLayout(nullptr);
            ctx->VSSetShader(blit_vs.Get(), nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, blit_cb.GetAddressOf());
            ctx->PSSetShader(blit_ps.Get(), nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, blit_cb.GetAddressOf());
            ctx->PSSetSamplers(0, 1, blit_sampler.GetAddressOf());

            // linear_src: sampling the linear-light persistence buffer
            // (set for the pass that consumes it, cleared elsewhere).
            float linear_src = 0.0f;
            auto upload_cb = [&](float u0, float v0, float u1, float v1,
                                 float comp_flag, float crt_mode, float vw, float vh) {
                D3D11_MAPPED_SUBRESOURCE mapped;
                ctx->Map(blit_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
                float cb_data[20] = {
                    u0, v0, u1, v1,
                    comp_flag,
                    (float)src_w,
                    (float)src_h,
                    comp_grayscale ? 1.0f : 0.0f,
                    comp_ri, comp_rq, comp_gi, comp_gq,
                    comp_bi, comp_bq, 0.0f /* sharpness */, linear_src,
                    crt_mode, vw, vh, mask_scale
                };
                memcpy(mapped.pData, cb_data, sizeof(cb_data));
                ctx->Unmap(blit_cb.Get(), 0);
            };

            if (bezel_on) {
                // ---- Bezel monitor composite (fullscreen) ----
                // P1: decode the full scan 1:1 into the dot intermediate.
                upload_cb(0, 0, 1, 1, composite_on ? 1.0f : 0.0f, 0.0f,
                          (float)src_w, (float)src_h);
                ctx->OMSetRenderTargets(1, crt_src_rtv.GetAddressOf(), nullptr);
                D3D11_VIEWPORT src_vp = { 0, 0,
                    (float)src_w, (float)src_h, 0, 1 };
                ctx->RSSetViewports(1, &src_vp);
                ID3D11ShaderResourceView* p1_srvs[3] = {
                    srv, comp_table_srv.Get(), rasterizer->index_srv()
                };
                ctx->PSSetShaderResources(0, 3, p1_srvs);
                ctx->Draw(3, 0);
                ID3D11ShaderResourceView* null3[3] = {};
                ctx->PSSetShaderResources(0, 3, null3);

                // P1b: phosphor persistence. The decoded field excites the
                // screen; previous excitation decays into it. Runs at dot
                // resolution in linear light, ping-ponged frame to frame.
                ID3D11ShaderResourceView* phos_out = crt_src_srv.Get();
                if (phos_ps && phos_rtv[0]) {
                    uint64_t pnow = clk_cycles ? *clk_cycles : 0;
                    float pdt = (phos_clk && pnow > phos_clk)
                        ? (float)((double)(pnow - phos_clk) / 4772727.0)
                        : 1.0f / 59.92f;
                    phos_clk = pnow;
                    if (pdt > 0.25f) pdt = 0.25f;   // paused/stepped sim
                    int psrc = phos_cur, pdst = phos_cur ^ 1;
                    // crt0.y = dt seconds, crt0.z = persistence scale
                    upload_cb(0, 0, 1, 1, 0.0f, 3.0f, pdt, bz_persist);
                    ctx->PSSetShader(phos_ps.Get(), nullptr, 0);
                    ctx->OMSetRenderTargets(1, phos_rtv[pdst].GetAddressOf(), nullptr);
                    ctx->RSSetViewports(1, &src_vp);
                    ID3D11ShaderResourceView* ph_srvs[2] = {
                        crt_src_srv.Get(), phos_srv[psrc].Get()
                    };
                    ctx->PSSetShaderResources(0, 2, ph_srvs);
                    ctx->Draw(3, 0);
                    ID3D11ShaderResourceView* null2[2] = {};
                    ctx->PSSetShaderResources(0, 2, null2);
                    ctx->PSSetShader(blit_ps.Get(), nullptr, 0);
                    phos_cur = pdst;
                    phos_out = phos_srv[pdst].Get();
                    linear_src = 1.0f;  // P2 now samples linear light
                }

                // P2: CRT-scale the PAINTED scan (border included) into the
                // mipped tube texture. The painted window comes from the
                // rasterizer: hsync/retrace excluded, border included, and
                // only the current frame's scanlines (see painted_rect()).
                auto pr = rasterizer->painted_rect();
                mask_scale = -1.0f;  // clean signal: no aperture mask in the tube
                upload_cb(pr.u0, pr.v0, pr.u1, pr.v1, 0.0f, 2.0f,
                          (float)TUBE_W, (float)TUBE_H);
                ctx->OMSetRenderTargets(1, tube_rtv.GetAddressOf(), nullptr);
                D3D11_VIEWPORT tube_vp = { 0, 0, (float)TUBE_W, (float)TUBE_H, 0, 1 };
                ctx->RSSetViewports(1, &tube_vp);
                ID3D11ShaderResourceView* p2_srvs[1] = { phos_out };
                ctx->PSSetShaderResources(0, 1, p2_srvs);
                ctx->Draw(3, 0);
                ID3D11ShaderResourceView* null1[1] = {};
                ctx->PSSetShaderResources(0, 1, null1);
                ctx->OMSetRenderTargets(0, nullptr, nullptr);
                ctx->GenerateMips(tube_srv.Get());
                linear_src = 0.0f;  // later passes read gamma-encoded sources

                // ---- HV supply droop under beam load ----
                // The tube's smallest mip is the frame's average luminance =
                // average beam current. Copy it out now, read the 2-frame-old
                // copy (latency is nothing against the supply time constant),
                // and low-pass it: the high-voltage rail droops under beam
                // load, and deflection sensitivity rises as it droops, so
                // bright pictures swell slightly and dim; the supply recovers
                // over a few hundred ms.
                float hv_size = 1.0f, hv_gain = 1.0f, hv_glow = 1.0f;
                float emission = 0.0f;
                {
                    UINT last_mip = 0;
                    for (int d = (std::max)(TUBE_W, TUBE_H); d > 1; d >>= 1)
                        ++last_mip;
                    int w = (int)(beam_ring_n % 3);
                    int r = (int)((beam_ring_n + 1) % 3);  // oldest in ring
                    ctx->CopySubresourceRegion(beam_ring[w].Get(), 0, 0, 0, 0,
                                               tube_tex.Get(), last_mip, nullptr);
                    if (beam_ring_n >= 2) {
                        D3D11_MAPPED_SUBRESOURCE bm;
                        if (SUCCEEDED(ctx->Map(beam_ring[r].Get(), 0,
                                               D3D11_MAP_READ, 0, &bm))) {
                            const uint8_t* px = (const uint8_t*)bm.pData;
                            float luma = (0.2126f * px[0] + 0.7152f * px[1] +
                                          0.0722f * px[2]) / 255.0f;
                            ctx->Unmap(beam_ring[r].Get(), 0);
                            // Beam current tracks LINEAR light, not encoded
                            // values: square the gamma-space average so dark
                            // text screens (~0.08 encoded) barely load the
                            // supply while a paper-white page (~0.75) does.
                            float beam = luma * luma;
                            // No cathode emission (or no EHT) = no beam, no
                            // load on the supply. Uses last frame's cathode
                            // temperature; one frame of lag is nothing.
                            float egate = (bz_power && cathode_temp > 1e-4f)
                                ? cathode_temp * cathode_temp *
                                  std::exp(11.0f * (1.0f - 1.0f / cathode_temp))
                                : 0.0f;
                            beam *= egate;
                            auto bnow = std::chrono::steady_clock::now();
                            float bdt = (hv_load_t.time_since_epoch().count() != 0)
                                ? std::chrono::duration<float>(bnow - hv_load_t).count()
                                : 1.0f / 60.0f;
                            hv_load_t = bnow;
                            if (bdt > 0.1f) bdt = 0.1f;
                            // Asymmetric response: the HV rail collapses fast
                            // when beam load jumps, then the regulation loop
                            // pulls it back slowly. This fast-collapse/slow-
                            // recover shape is physically defensible (supplies
                            // sag faster than they recover) but the specific
                            // 60/350 ms constants are a plausible choice, not
                            // measured from a 5153 -- tune to taste.
                            float tau = (beam > hv_load) ? 0.06f : 0.35f;
                            hv_load += (beam - hv_load) *
                                       (1.0f - std::exp(-bdt / tau));
                        }
                    }
                    beam_ring_n++;

                    // ---- Vertical hold (injection-locked oscillator) ----
                    // A locked monitor shows a steady, centered picture: each
                    // signal vsync arrives one nominal field apart and resets
                    // the sweep to the same point, so there is NO steady offset.
                    // A picture roll happens only on a DISTURBANCE -- a field
                    // whose vsync arrives early or late (the CRTC reprogram on a
                    // mode change emits one short/long field). That timing error
                    // displaces the sweep; the weak injection lock then pulls it
                    // back over several fields. vosc_phase = current offset.
                    if ((cga || ega) && clk_cycles) {
                        const double kClkHz = 4772727.0;
                        uint64_t vnow = *clk_cycles;
                        uint64_t vs = cga ? cga->last_vsync_clk()
                                          : ega->last_vsync_clk();
                        if (vosc_last_vsync == 0 || vs < vosc_last_vsync)
                            vosc_last_vsync = vs;  // init / sim reset
                        if (vs != vosc_last_vsync && vs > 0 && vs <= vnow) {
                            double signal_dt = (double)(vs - vosc_last_vsync)
                                               / kClkHz;
                            vosc_last_vsync = vs;
                            // The oscillator entrains to the SIGNAL's field
                            // rate -- a locked monitor has zero standing error
                            // at ANY stable rate (it never compares against an
                            // absolute 59.92 Hz). Only a CHANGE in field timing
                            // -- the short/long field of a CRTC reprogram, or a
                            // mode with different frame length -- disturbs it,
                            // and the disturbance decays as it re-entrains.
                            if (vosc_period <= 0.0 ||
                                std::fabs(signal_dt / vosc_period - 1.0) > 0.5)
                                vosc_period = signal_dt;  // init / wild glitch
                            double err = (signal_dt - vosc_period) / vosc_period;
                            vosc_period += (signal_dt - vosc_period) * 0.10;
                            // V-hold detune: 0 at 59.92 (locked); lower it and
                            // a constant beat rolls the picture continuously.
                            double beat = (double)bz_vhold / 59.92 - 1.0;
                            // Weak injection lock: pull-in 0.75/field (gain
                            // 0.25) matches frame-stepped 5153 video -- a big
                            // jump climbs back over ~8 fields, settles in ~3.
                            vosc_phase = (vosc_phase + err + beat) * 0.75;
                            v_roll = (float)vosc_phase;
                        }
                    }

                    // ---- Cathode thermionics + power switching ----
                    // The heater drags the cathode to operating temperature
                    // with a ~6 s first-order lag (cooling ~25 s when off).
                    // Light output follows Richardson-Dushman emission,
                    // J ~ T^2 exp(-W/kT), normalized at the operating point:
                    // oxide cathode W ~= 1.0 eV at T_op ~= 1050 K gives
                    // W/(k T_op) ~= 11. Result: essentially dark below ~70%
                    // temperature -- a cold CRT shows nothing for seconds,
                    // then fades in; a quick power blip barely dims. Power
                    // OFF is dark immediately (no EHT accelerating voltage)
                    // but the cathode stays warm, so a fast off-on comes
                    // right back -- rolling, because the restarted vertical
                    // oscillator has no memory of the signal's phase.
                    {
                        uint64_t cnow = clk_cycles ? *clk_cycles : 0;
                        if (cath_clk == 0 || cath_clk > cnow) cath_clk = cnow;
                        float cdt = (float)((double)(cnow - cath_clk) / 4772727.0);
                        cath_clk = cnow;
                        if (cdt > 0.25f) cdt = 0.25f;
                        // Time constants compressed ~10x from reality (real
                        // heaters take 10-20 s to full brightness; nobody
                        // wants to wait that out in an emulator). The
                        // Richardson curve shape is preserved: brief black,
                        // quick dim fade-in, full at ~2 s; short power blips
                        // dim but come right back.
                        float ctarget = bz_power ? 1.0f : 0.0f;
                        float ctau = bz_power ? 0.45f : 8.0f;
                        cathode_temp += (ctarget - cathode_temp) *
                                        (1.0f - std::exp(-cdt / ctau));
                        if (cathode_temp > 1e-4f) {
                            float t = cathode_temp;
                            emission = t * t * std::exp(11.0f * (1.0f - 1.0f / t));
                        }
                        // Power-on edge: the deflection oscillator restarts
                        // with an arbitrary phase relative to the signal --
                        // derived from where in the field the switch landed
                        // (emulated time, no RNG). Entrainment was lost.
                        if (bz_power && !prev_bz_power && (cga || ega)) {
                            double vfield = (vosc_period > 0.0)
                                ? vosc_period : 1.0 / 59.92;
                            double fpos = std::fmod(
                                (double)(cnow - (cga ? cga->last_vsync_clk()
                                                     : ega->last_vsync_clk()))
                                / 4772727.0, vfield) / vfield;
                            vosc_phase = fpos - 0.5;  // +/- half a field
                            v_roll = (float)vosc_phase;
                            vosc_period = 0.0;
                        }
                        prev_bz_power = bz_power;
                    }

                    // Calibrated to a real IBM 5153: a VOGONS owner measured
                    // ~1/16"-3/32" of breathing edge-to-edge on an ~8.3"-wide
                    // tube = 0.75-1.1% black->white, and considered that
                    // notable (i.e. slightly worn). So strength 1.0 = ~1.3%
                    // total swell = a healthy-but-real 5153; 2.0 pushes toward
                    // a tired flyback. The 5153 is known for bright=blurrier,
                    // so the droop also softens focus (glow spill) and dims.
                    hv_size = 1.0f + bz_hv_droop * 0.013f * hv_load;
                    hv_gain = 1.0f - bz_hv_droop * 0.060f * hv_load;
                    hv_glow = 1.0f + bz_hv_droop * 0.400f * hv_load;
                }

                // P3: composite plate + LED + warped tube + moment glow.
                {
                    D3D11_MAPPED_SUBRESOURCE mapped;
                    ctx->Map(bezel_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
                    // Aperture cell = 1 physical output pixel (the magenta/
                    // green subpixel trick needs to drive the panel's actual
                    // RGB subpixels), stepping to 2px only past ~1440p so the
                    // grille doesn't vanish on very high-DPI panels.
                    // The EGA triad-stripe mask stays at 1px at any DPI: a
                    // 3px triad period on a 4K picture (~870 triads across)
                    // matches the 5154's 0.31mm dot pitch (~775 triads across
                    // the 9.5" visible width); 2px cells would halve that
                    // density and make the mask twice as coarse as the tube.
                    float triad_px = (!ega && dst_h * bz_zoom > 1600.0f) ? 2.0f : 1.0f;
                    float bcb[24] = {
                        0, 0, 1, 1,
                        bz_hsize * hv_size, bz_vsize * hv_size,
                        bz_hpos, bz_vpos,
                        bz_bright, bz_contrast, bz_gain * hv_gain, bz_bench,
                        0.008f, 0.970f, 0.079f, 0.956f,   // visible tube UV window
                        bz_glow * hv_glow, bz_power ? 1.0f : 0.0f,
                        (float)TUBE_W, (float)TUBE_H,
                        // Mask pattern: CGA gets the 5153-era magenta/green
                        // grille, EGA the 5154's RGB triad stripes.
                        triad_px, emission,
                        crt_scaler ? (ega ? 2.0f : 1.0f) : 0.0f, v_roll
                    };
                    memcpy(mapped.pData, bcb, sizeof(bcb));
                    ctx->Unmap(bezel_cb.Get(), 0);
                }
                ctx->VSSetConstantBuffers(0, 1, bezel_cb.GetAddressOf());
                ctx->PSSetShader(bezel_ps.Get(), nullptr, 0);
                ctx->PSSetConstantBuffers(0, 1, bezel_cb.GetAddressOf());
                ID3D11SamplerState* samps[2] = { blit_sampler.Get(), bezel_samp_lin.Get() };
                ctx->PSSetSamplers(0, 2, samps);
                ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
                // Overscan: enlarge the 4:3 dest viewport about its center so
                // the case fills more of the frame, cropping dead plate margin
                // equally on all sides. Rasterizer clips the off-screen part.
                D3D11_VIEWPORT bez_vp = dst_vp;
                bez_vp.Width  = dst_vp.Width  * bz_zoom;
                bez_vp.Height = dst_vp.Height * bz_zoom;
                bez_vp.TopLeftX = dst_vp.TopLeftX - (bez_vp.Width  - dst_vp.Width)  * 0.5f;
                bez_vp.TopLeftY = dst_vp.TopLeftY - (bez_vp.Height - dst_vp.Height) * 0.5f;
                ctx->RSSetViewports(1, &bez_vp);
                ID3D11ShaderResourceView* p3_srvs[10] = {
                    bezel_srv[0].Get(), bezel_srv[1].Get(), bezel_srv[2].Get(),
                    bezel_srv[3].Get(), bezel_srv[4].Get(), bezel_srv[5].Get(),
                    bezel_srv[6].Get(), bezel_srv[7].Get(), bezel_srv[8].Get(),
                    tube_srv.Get()
                };
                ctx->PSSetShaderResources(0, 10, p3_srvs);
                ctx->Draw(3, 0);
                ID3D11ShaderResourceView* null10[10] = {};
                ctx->PSSetShaderResources(0, 10, null10);
                // restore blit shader/CB for any later passes this frame
                ctx->PSSetShader(blit_ps.Get(), nullptr, 0);
                ctx->VSSetConstantBuffers(0, 1, blit_cb.GetAddressOf());
                ctx->PSSetConstantBuffers(0, 1, blit_cb.GetAddressOf());
            } else if (crt_on) {
                // Pass 1: decode source (composite or raw) 1:1 into the
                // dot-resolution intermediate.
                upload_cb(0, 0, 1, 1, composite_on ? 1.0f : 0.0f, 0.0f,
                          (float)src_w, (float)src_h);
                ctx->OMSetRenderTargets(1, crt_src_rtv.GetAddressOf(), nullptr);
                D3D11_VIEWPORT src_vp = { 0, 0,
                    (float)src_w, (float)src_h, 0, 1 };
                ctx->RSSetViewports(1, &src_vp);
                ID3D11ShaderResourceView* p1_srvs[3] = {
                    srv, comp_table_srv.Get(), rasterizer->index_srv()
                };
                ctx->PSSetShaderResources(0, 3, p1_srvs);
                ctx->Draw(3, 0);
                ID3D11ShaderResourceView* null3[3] = {};
                ctx->PSSetShaderResources(0, 3, null3);

                // Pass 2: CRT-scale the intermediate to the back buffer.
                upload_cb(uv.u0, uv.v0, uv.u1, uv.v1, 0.0f, 2.0f, dst_w, dst_h);
                ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
                ctx->RSSetViewports(1, &dst_vp);
                ID3D11ShaderResourceView* p2_srvs[1] = { crt_src_srv.Get() };
                ctx->PSSetShaderResources(0, 1, p2_srvs);
                ctx->Draw(3, 0);
                ID3D11ShaderResourceView* null1[1] = {};
                ctx->PSSetShaderResources(0, 1, null1);
            } else {
                // Single pass: decode + crop straight to the back buffer.
                upload_cb(uv.u0, uv.v0, uv.u1, uv.v1,
                          composite_on ? 1.0f : 0.0f, 0.0f, dst_w, dst_h);
                ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
                ctx->RSSetViewports(1, &dst_vp);
                ID3D11ShaderResourceView* ps_srvs[3] = {
                    srv, comp_table_srv.Get(), rasterizer->index_srv()
                };
                ctx->PSSetShaderResources(0, 3, ps_srvs);
                ctx->Draw(3, 0);
                ID3D11ShaderResourceView* null_srvs[3] = {};
                ctx->PSSetShaderResources(0, 3, null_srvs);
            }
        }
    }
    // D2D rasterizers (MDA) already drew to the D2D target directly.
}

// ========================================================================
// Composite table build -- port of reenigne's update_cga16_color()
// (vid_cga_comp.c, 86Box/PCem/DOSBox). Old-style CGA (P/N 1501486,
// the 5150-era card). Monitor knobs fixed at their defaults:
// brightness 0, contrast 100, saturation 100, sharpness 0, hue 0.
// ========================================================================

// Measured chroma multiplexer output: entry [(L&7)<<5 | (R&7)<<2 | phase]
// is the composite level during the transition from color L to color R
// at carrier phase 0-3.
static const unsigned char comp_chroma_multiplexer[256] = {
      2,   2,  2,   2, 114, 174,   4,  3,   2,  1, 133, 135,   2, 113, 150,   4,
    133,   2,  1,  99, 151, 152,   2,  1,   3,  2,  96, 136, 151, 152, 151, 152,
      2,  56, 62,   4, 111, 250, 118,  4,   0, 51, 207, 137,   1, 171, 209,   5,
    140,  50, 54, 100, 133, 202,  57,  4,   2, 50, 153, 149, 128, 198, 198, 135,
     32,   1, 36,  81, 147, 158,   1, 42,  33,  1, 210, 254,  34, 109, 169,  77,
    177,   2,  0, 165, 189, 154,   3, 44,  33,  0,  91, 197, 178, 142, 144, 192,
      4,   2, 61,  67, 117, 151, 112, 83,   4,  0, 249, 255,   3, 107, 249, 117,
    147,   1, 50, 162, 143, 141,  52, 54,   3,  0, 145, 206, 124, 123, 192, 193,
     72,  78,  2,   0, 159, 208,   4,  0,  53, 58, 164, 159,  37, 159, 171,   1,
    248, 117,  4,  98, 212, 218,   5,  2,  54, 59,  93, 121, 176, 181, 134, 130,
      1,  61, 31,   0, 160, 255,  34,  1,   1, 58, 197, 166,   0, 177, 194,   2,
    162, 111, 34,  96, 205, 253,  32,  1,   1, 57, 123, 125, 119, 188, 150, 112,
     78,   4,  0,  75, 166, 180,  20, 38,  78,  1, 143, 246,  42, 113, 156,  37,
    252,   4,  1, 188, 175, 129,   1, 37, 118,  4,  88, 249, 202, 150, 145, 200,
     61,  59, 60,  60, 228, 252, 117, 77,  60, 58, 248, 251,  81, 212, 254, 107,
    198,  59, 58, 169, 250, 251,  81, 80, 100, 58, 154, 250, 251, 252, 252, 252
};

static const double comp_intensity[4] = {
    77.175381, 88.654656, 166.564623, 174.228438
};

void DxState::update_composite_table(uint8_t cgamode) {
    constexpr double tau = 6.28318531;

    // Old CGA: composite = chroma + intensity.
    double min_v = comp_chroma_multiplexer[0] + comp_intensity[0];
    double max_v = comp_chroma_multiplexer[255] + comp_intensity[3];
    double mode_contrast = 256.0 / (max_v - min_v);
    double mode_brightness = -min_v * mode_contrast;
    double mode_hue = ((cgamode & 3) == 1) ? 14.0 : 4.0;  // hires text : other
    double mode_saturation = 2.9;  // saturation 100%, old CGA

    for (int x = 0; x < 1024; ++x) {
        int phase = x & 3;
        int right = (x >> 2) & 15;
        int left  = (x >> 6) & 15;
        int rc = right;
        int lc = left;
        if (cgamode & 0x04) {  // BW bit: chroma forced to 0 or 7
            rc = (right & 8) | ((right & 7) != 0 ? 7 : 0);
            lc = (left & 8) | ((left & 7) != 0 ? 7 : 0);
        }
        double c = comp_chroma_multiplexer[((lc & 7) << 5) | ((rc & 7) << 2) | phase];
        double i = comp_intensity[(left >> 3) | ((right >> 2) & 2)];
        comp_table[x] = (int)((c + i) * mode_contrast + mode_brightness);
    }

    // Decoder phase calibration from the burst: color 6 is the colorburst
    // waveform the CGA emits during blanking.
    double i = comp_table[6 * 68] - comp_table[6 * 68 + 2];
    double q = comp_table[6 * 68 + 1] - comp_table[6 * 68 + 3];

    double a = tau * (33.0 + 90.0 + mode_hue) / 360.0;
    double cs = std::cos(a);
    double sn = std::sin(a);
    double r = 256.0 * mode_saturation / std::sqrt(i * i + q * q);

    double iq_adjust_i = -(i * cs + q * sn) * r;
    double iq_adjust_q = (q * cs - i * sn) * r;

    constexpr double ri = 0.9563, rq = 0.6210;
    constexpr double gi = -0.2721, gq = -0.6474;
    constexpr double bi = -1.1069, bq = 1.7046;

    comp_ri = (float)(int)(ri * iq_adjust_i + rq * iq_adjust_q);
    comp_rq = (float)(int)(-ri * iq_adjust_q + rq * iq_adjust_i);
    comp_gi = (float)(int)(gi * iq_adjust_i + gq * iq_adjust_q);
    comp_gq = (float)(int)(-gi * iq_adjust_q + gq * iq_adjust_i);
    comp_bi = (float)(int)(bi * iq_adjust_i + bq * iq_adjust_q);
    comp_bq = (float)(int)(-bi * iq_adjust_q + bq * iq_adjust_i);

    // Luma-only decode on the BW bit only (no colorburst in the encoded
    // signal).  MartyPC -- the compatibility reference for 8088 MPH --
    // does not model a monitor color-killer for the no-burst 80-col
    // text case (black border), and always decodes chroma otherwise.
    comp_grayscale = (cgamode & 0x04) != 0;

    spdlog::info("[Composite] table rebuilt: mode=0x{:02X} hue={} {}",
                 cgamode, mode_hue, comp_grayscale ? "(grayscale)" : "");
}

void DxState::render_overlay() {
    // Update MHz calculation every frame.
    if (clk_cycles) {
        auto now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now - last_time).count();
        if (elapsed >= 0.5) {  // update every 500ms for stability
            uint64_t cur = *clk_cycles;
            double delta = static_cast<double>(cur - last_cycles);
            effective_mhz = (delta / elapsed) / 1e6;
            // Share of those cycles the interpreter ran. A rebuilt system
            // has a new scheduler whose count starts again from zero.
            uint64_t icur = scheduler ? scheduler->interp_cycles() : 0;
            uint64_t idelta = icur >= last_interp ? icur - last_interp : icur;
            interp_pct = delta > 0.0 ? (std::min)(100.0, 100.0 * static_cast<double>(idelta) / delta) : 0.0;
            last_interp = icur;
            last_cycles = cur;
            last_time = now;
        }
    }

    // ImGui overlay
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    // Deferred save (paused last frame, clock thread now parked)
    if (save_pending && scheduler && cpu) {
        save_pending = false;
        std::filesystem::create_directories("saves");
        auto now = std::chrono::system_clock::now();
        auto tt = std::chrono::system_clock::to_time_t(now);
        struct tm lt;
        localtime_s(&lt, &tt);
        char fname[64];
        std::snprintf(fname, sizeof(fname), "saves/bench_%04d%02d%02d_%02d%02d%02d.b51",
                      lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                      lt.tm_hour, lt.tm_min, lt.tm_sec);
        bench::save_system(*scheduler, cpu, clk_gen, fname);
        if (was_running_before_save) scheduler->resume();
    }

    // F12 toggles debugger panel.
    if (ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false) && dbg_visible)
        *dbg_visible = !*dbg_visible;

    // --- Right-click context menu (same as bottom-right Menu) ---
    if (!ImGui::GetIO().WantCaptureMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        ImGui::OpenPopup("MainMenu");

    if (ImGui::BeginPopup("MainMenu")) {
        if (ImGui::MenuItem("System"))        system_open = !system_open;
        if (ImGui::MenuItem("Board"))         board_view.toggle();
        if (ImGui::MenuItem("Debugger"))      { if (dbg_visible) *dbg_visible = !*dbg_visible; }
        if (ImGui::MenuItem("Bus"))           bus_view_open = !bus_view_open;
        if (ImGui::MenuItem("Memory"))        mem_view_open = !mem_view_open;
        if (cga && ImGui::MenuItem("CGA"))   cga_debug_open = !cga_debug_open;
        if (clk_gen && ImGui::MenuItem("Throttle 4.77 MHz", nullptr, clk_gen->throttle()))
            clk_gen->set_throttle(!clk_gen->throttle());
        ImGui::EndPopup();
    }

    // --- Status + Menu HUD (bottom-right) ---
    {
        ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoNav |
            ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing;

        ImGui::SetNextWindowBgAlpha(0.6f);
        ImGui::SetNextWindowPos(
            ImVec2((float)winW - 10.0f, (float)winH - 10.0f),
            ImGuiCond_Always,
            ImVec2(1.0f, 1.0f));

        ImGui::Begin("##stats", nullptr, flags);

        // Menu button (centered)
        {
            float btn_w = ImGui::CalcTextSize("  Menu  ").x + ImGui::GetStyle().FramePadding.x * 2;
            float avail = ImGui::GetContentRegionAvail().x;
            if (avail > btn_w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - btn_w) * 0.5f);
            if (ImGui::Button("  Menu  "))
                ImGui::OpenPopup("MainMenu");

            if (ImGui::BeginPopup("MainMenu")) {
                if (ImGui::MenuItem("System"))        system_open = !system_open;
                if (ImGui::MenuItem("Board"))         board_view.toggle();
                if (ImGui::MenuItem("Debugger"))      { if (dbg_visible) *dbg_visible = !*dbg_visible; }
                if (ImGui::MenuItem("Bus"))           bus_view_open = !bus_view_open;
                if (ImGui::MenuItem("Memory"))        mem_view_open = !mem_view_open;
                if (cga && ImGui::MenuItem("CGA"))   cga_debug_open = !cga_debug_open;
                if (clk_gen && ImGui::MenuItem("Throttle 4.77 MHz", nullptr, clk_gen->throttle()))
                    clk_gen->set_throttle(!clk_gen->throttle());
                ImGui::EndPopup();
            }
        }

        // Status: PAUSED or MHz (clickable to toggle, centered)
        bool paused = scheduler && scheduler->is_paused();
        {
            const char* label = paused ? "PAUSED" : nullptr;
            char mhz_buf[32];
            if (!paused) snprintf(mhz_buf, sizeof(mhz_buf), "%.2f MHz", effective_mhz);
            const char* text = paused ? "PAUSED" : mhz_buf;
            float tw = ImGui::CalcTextSize(text).x;
            float av = ImGui::GetContentRegionAvail().x;
            if (av > tw) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (av - tw) * 0.5f);
        }
        if (paused)
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "PAUSED");
        else
            ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "%.2f MHz", effective_mhz);
        if (scheduler && ImGui::IsItemClicked()) {
            if (paused) scheduler->resume(); else scheduler->pause();
            if (dbg_visible) *dbg_visible = !paused;
        }
        ImGui::End();
    }

    // --- Debugger panel (top-left, translucent) ---
    if (dbg_visible && *dbg_visible && scheduler)
        render_debugger();

    // --- Memory viewer (separate window) ---
    if (mem_view_open && mem)
        render_memory_viewer();

    // --- Bus analyzer (separate window) ---
    if (bus_view_open && bus_probe)
        render_bus_analyzer();

    // --- System window ---
    if (system_open)
        render_system_window();

    // --- CGA debug window ---
    if (cga_debug_open && cga)
        render_cga_debug();

    // --- PCB board view ---
    // No function-key shortcut: F1-F12 belong to the guest (DOS apps use
    // them heavily). Toggle from the menu instead.
    board_view.imgui_window(ctx.Get());

    ImGui::Render();

    ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

void DxState::render_debugger() {
    static constexpr int DISASM_LINES = 21;  // total visible lines
    static constexpr int MID_LINE = DISASM_LINES / 2;  // IP target row

    // Layout:  1 toolbar (buttons) + 1 toolbar (break/t-state/dma/dump)
    //        + 1 separator + 1 CLK + 3 regs + 1 flags/PIC + 1 PIT
    //        + 1 separator + 1 view addr + DISASM_LINES = DISASM_LINES + 11
    // Plus title bar + frame padding.
    static constexpr int CONTENT_LINES = DISASM_LINES + 11;
    // "F000:FFFF  FF FF FF FF FF FF  mov word [bp+si+0x1234], 0x5678"
    // = ~60 chars.  Consolas at 14px base: char width ~ 8.4px * dpi_scale.
    static constexpr int LINE_CHARS = 62;

    ImGuiWindowFlags dbg_flags =
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize;

    float line_h = ImGui::GetTextLineHeightWithSpacing();
    float char_w = ImGui::CalcTextSize("X").x;
    float pad = ImGui::GetStyle().WindowPadding.x * 2;
    float title_h = ImGui::GetFrameHeight();  // title bar
    float w = char_w * LINE_CHARS + pad;
    float h = line_h * CONTENT_LINES + title_h + pad;

    ImGui::SetNextWindowBgAlpha(0.90f);
    ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Once);
    ImGui::SetNextWindowSize(ImVec2(w, h));

    ImGui::Begin("Debugger [`]", dbg_visible, dbg_flags);

    bool paused = scheduler->is_paused();

    // --- Toolbar ---
    // Buttons only, no function-key shortcuts: F1-F12 are reserved for the
    // guest, which needs them for DOS applications.
    {
        float btn_w = ImGui::CalcTextSize("Resume").x + ImGui::GetStyle().FramePadding.x * 2;
        if (paused) {
            if (ImGui::Button("Resume", ImVec2(btn_w, 0))) scheduler->resume();
        } else {
            if (ImGui::Button("Pause ", ImVec2(btn_w, 0))) scheduler->pause();
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!paused);
    // Step Over -- run until next instruction at same stack level
    bool do_step_over = ImGui::Button("Over");
    if (do_step_over && cpu && mem) {
        uint16_t cs = cpu->regs16_ro()[IC_8088::CS];
        uint16_t ip = cpu->ip();
        uint16_t sp = cpu->regs16_ro()[IC_8088::SP];
        uint32_t phys = ((uint32_t)cs << 4) + ip;
        uint8_t buf[15];
        mem->read(phys & 0xFFFFF, buf, 15);
        ZydisDecodedInstruction instr;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        uint16_t len = 1;
        if (ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, buf, 15, &instr, operands)))
            len = (uint16_t)instr.length;
        scheduler->step_over(ip + len, sp);
    }
    ImGui::SameLine();
    // Step Into -- single instruction
    if (ImGui::Button("Into"))
        scheduler->step_instruction();
    ImGui::SameLine();
    // Cycle -- single CLK cycle
    if (ImGui::Button("Cycle"))
        scheduler->step_cycle();
    ImGui::EndDisabled();

    // --- Second toolbar row: breakpoint, T-state, DMA, dumps ---
    ImGui::Text("Break:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(char_w * 11);
    if (ImGui::InputText("##brk", brk_addr_buf, sizeof(brk_addr_buf),
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
        unsigned seg = 0, off = 0;
        uint32_t linear = UINT32_MAX;
        if (sscanf(brk_addr_buf, "%x:%x", &seg, &off) == 2)
            linear = ((seg << 4) + off) & 0xFFFFF;
        else if (sscanf(brk_addr_buf, "%x", &off) == 1)
            linear = off & 0xFFFFF;
        scheduler->set_break_address(linear);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("seg:off or linear. Enter to set.");

    if (!cpu) { ImGui::End(); return; }

    {
        static const char* t_names[] = {"Ti", "T1", "T2", "T3", "Tw", "T4"};
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "%s",
            t_names[static_cast<int>(cpu->t_state())]);
    }
    if (dma) {
        static const char* dma_names[] = {
            "SI", "BREQ", "S1", "S2", "S3", "S4",
            "M2M-S1", "M2M-S2", "M2M-S3", "M2M-S4"
        };
        ImGui::SameLine();
        const char* ds = dma_names[static_cast<int>(dma->state())];
        int ch = dma->active_channel();
        if (ch >= 0)
            ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "DMA:%s/CH%d", ds, ch);
        else
            ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "DMA:%s", ds);
    }
    // Dump buttons (same row, right side)
    if (paused) {
        if (cga) {
            ImGui::SameLine();
            if (ImGui::Button("Dump VRAM")) {
                FILE* f = fopen("cga_vram.bin", "wb");
                if (f) {
                    fwrite(cga->vram(), 1, ISA_CGA::FB_SIZE, f);
                    fclose(f);
                    spdlog::info("[CGA] VRAM dumped to cga_vram.bin ({} bytes)", ISA_CGA::FB_SIZE);
                }
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Write 16KB CGA VRAM (0xB8000) to cga_vram.bin");
        }
        if (cpu && mem) {
            ImGui::SameLine();
            if (ImGui::Button("Dump Seg")) {
                uint16_t dump_cs = view_follow ? cpu->regs16_ro()[IC_8088::CS] : view_cs;
                uint32_t base = (uint32_t)dump_cs << 4;
                uint8_t seg_buf[0x10000];
                mem->read(base & 0xFFFFF, seg_buf, 0x10000);
                char fname[64];
                snprintf(fname, sizeof(fname), "seg_%04X.bin", dump_cs);
                FILE* f = fopen(fname, "wb");
                if (f) {
                    fwrite(seg_buf, 1, 0x10000, f);
                    fclose(f);
                    spdlog::info("[DBG] Segment {:04X} dumped to {} (64KB from {:05X}h)",
                                 dump_cs, fname, base);
                }
            }
            if (ImGui::IsItemHovered()) {
                uint16_t dump_cs = view_follow ? cpu->regs16_ro()[IC_8088::CS] : view_cs;
                ImGui::SetTooltip("Dump %04X (64KB from %05Xh) to seg_%04X.bin",
                                  dump_cs, (uint32_t)dump_cs << 4, dump_cs);
            }
        }
    }

    ImGui::Separator();
    if (clk_cycles)
        ImGui::Text("CLK: %" PRIu64 "  %.2f MHz", *clk_cycles, effective_mhz);

    const uint16_t* r = cpu->regs16_ro();
    const uint8_t* r8 = cpu->regs8_ro();
    using R = IC_8088::Reg16;
    using F = IC_8088::Flag;

    // --- Registers (segment:offset pairs) ---
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 1.0f, 0.4f, 1.0f));
    ImGui::Text("AX=%04X  BX=%04X  CX=%04X  DX=%04X  BP=%04X",
                 r[R::AX], r[R::BX], r[R::CX], r[R::DX], r[R::BP]);
    ImGui::Text("CS:IP=%04X:%04X  DS:SI=%04X:%04X",
                 r[R::CS], cpu->ip(), r[R::DS], r[R::SI]);
    ImGui::Text("SS:SP=%04X:%04X  ES:DI=%04X:%04X",
                 r[R::SS], r[R::SP], r[R::ES], r[R::DI]);

    char fl[] = "---------";
    if (r8[F::OF]) fl[0] = 'O'; if (r8[F::DF]) fl[1] = 'D';
    if (r8[F::IF]) fl[2] = 'I'; if (r8[F::TF]) fl[3] = 'T';
    if (r8[F::SF]) fl[4] = 'S'; if (r8[F::ZF]) fl[5] = 'Z';
    if (r8[F::AF]) fl[6] = 'A'; if (r8[F::PF]) fl[7] = 'P';
    if (r8[F::CF]) fl[8] = 'C';
    ImGui::Text("%s", fl);
    if (pic) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f),
            "  IRR=%02X ISR=%02X IMR=%02X", pic->irr(), pic->isr(), pic->imr());
    }
    ImGui::PopStyleColor();
    if (pit) {
        auto ch = pit->channel_info(0);
        ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f),
            "PIT0: M%d cnt=%04X rl=%04X OUT=%d gate=%d %s%s",
            ch.mode, ch.count, ch.reload, ch.out, ch.gate,
            ch.counting ? "run" : "stop", ch.null_count ? " null" : "");
    }

    // --- Disassembly (DOSBox-style persistent view) ---
    if (!mem || !paused) { ImGui::End(); return; }

    ImGui::Separator();

    uint16_t cs = r[R::CS];
    uint16_t ip = cpu->ip();

    // Initialize view to CS:IP on first frame.
    if (!view_init) {
        view_cs = cs;
        view_ip = ip;
        view_follow = true;
        view_init = true;
        snprintf(view_addr_buf, sizeof(view_addr_buf), "%04X:%04X", cs, ip);
    }

    // View address bar: [View: ____:____] [CS:IP]
    ImGui::Text("View:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(char_w * 11);
    if (ImGui::InputText("##view", view_addr_buf, sizeof(view_addr_buf),
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
        unsigned vseg = 0, voff = 0;
        if (sscanf(view_addr_buf, "%x:%x", &vseg, &voff) == 2) {
            view_cs = (uint16_t)vseg;
            view_ip = (uint16_t)voff;
            view_follow = false;
            cursor_line = 0;
        } else if (sscanf(view_addr_buf, "%x", &voff) == 1) {
            view_cs = (uint16_t)(voff >> 4);
            view_ip = (uint16_t)(voff & 0xF);
            view_follow = false;
            cursor_line = 0;
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("seg:off or linear. Enter to jump.");
    ImGui::SameLine();
    if (ImGui::Button("CS:IP")) {
        view_cs = cs;
        view_ip = ip;
        view_follow = true;
        snprintf(view_addr_buf, sizeof(view_addr_buf), "%04X:%04X", cs, ip);
    }
    if (!view_follow) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "(free)");
    }

    // In follow mode, re-sync view when CS changes or IP jumps out of view.
    if (view_follow && view_cs != cs) {
        view_cs = cs;
        view_ip = ip;
    }

    uint32_t cs_base = (uint32_t)view_cs << 4;

    // --- Disassemble helper lambda ---
    struct DisLine { uint16_t addr; uint8_t len; char hex[32]; char text[128]; };
    DisLine lines[DISASM_LINES];
    int ip_line = -1;
    bool ip_in_view_seg = (view_cs == cs);

    auto disassemble_view = [&]() {
        uint16_t cur = view_ip;
        ip_line = -1;
        for (int i = 0; i < DISASM_LINES; ++i) {
            lines[i].addr = cur;
            if (ip_in_view_seg && cur == ip) ip_line = i;

            uint8_t buf[15];
            mem->read((cs_base + cur) & 0xFFFFF, buf, 15);

            ZydisDecodedInstruction instr;
            ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
            if (ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, buf, 15, &instr, operands))) {
                ZydisFormatterFormatInstruction(&formatter, &instr, operands,
                    instr.operand_count, lines[i].text, sizeof(lines[i].text),
                    (uint64_t)cs_base + cur, ZYAN_NULL);
                lines[i].len = (uint8_t)instr.length;
                int hpos = 0;
                for (int b = 0; b < (int)instr.length && hpos < 28; ++b)
                    hpos += snprintf(lines[i].hex + hpos, 32 - hpos, "%02X ", buf[b]);
            } else {
                snprintf(lines[i].hex, 32, "%02X", buf[0]);
                snprintf(lines[i].text, 128, "db 0x%02X", buf[0]);
                lines[i].len = 1;
            }
            cur += lines[i].len;
        }
    };

    disassemble_view();

    // In follow mode, scroll the view so IP stays near the middle.
    if (view_follow && ip_in_view_seg) {
        bool need_redisasm = false;
        if (ip_line < 0) {
            view_ip = ip;
            need_redisasm = true;
        } else if (ip_line > MID_LINE) {
            int scroll = ip_line - MID_LINE;
            for (int i = 0; i < scroll; ++i)
                view_ip += lines[i].len;
            need_redisasm = true;
        }
        if (need_redisasm)
            disassemble_view();
    }

    // --- Keyboard / mouse navigation ---
    int scroll_lines = 0;
    bool arrow_down = false, arrow_up = false;

    if (ImGui::IsWindowFocused()) {
        arrow_down = ImGui::IsKeyPressed(ImGuiKey_DownArrow, true);
        arrow_up   = ImGui::IsKeyPressed(ImGuiKey_UpArrow, true);

        if (ImGui::IsKeyPressed(ImGuiKey_PageDown, true)) {
            if (view_follow) { view_follow = false; cursor_line = MID_LINE; }
            scroll_lines += DISASM_LINES - 2;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp, true)) {
            if (view_follow) { view_follow = false; cursor_line = MID_LINE; }
            scroll_lines -= DISASM_LINES - 2;
        }
    }
    if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0.0f) {
        scroll_lines += -(int)ImGui::GetIO().MouseWheel;
        if (view_follow) { view_follow = false; cursor_line = MID_LINE; }
    }

    // Arrow keys: move cursor, scroll at edges
    if (arrow_down) {
        if (view_follow) { view_follow = false; cursor_line = ip_line >= 0 ? ip_line : MID_LINE; }
        cursor_line++;
        if (cursor_line >= DISASM_LINES) { cursor_line = DISASM_LINES - 1; scroll_lines += 1; }
    }
    if (arrow_up) {
        if (view_follow) { view_follow = false; cursor_line = ip_line >= 0 ? ip_line : MID_LINE; }
        cursor_line--;
        if (cursor_line < 0) { cursor_line = 0; scroll_lines -= 1; }
    }

    if (scroll_lines != 0) {
        view_follow = false;
        int wheel = scroll_lines;
        if (wheel > 0) {
            // Scroll forward: advance view_ip by 'wheel' instruction lengths.
            uint16_t scan = view_ip;
            for (int i = 0; i < wheel; ++i) {
                uint8_t sb[15];
                mem->read((cs_base + scan) & 0xFFFFF, sb, 15);
                ZydisDecodedInstruction si;
                ZydisDecodedOperand so[ZYDIS_MAX_OPERAND_COUNT];
                if (ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, sb, 15, &si, so)))
                    scan += si.length;
                else
                    scan += 1;
            }
            view_ip = scan;
        } else {
            // Scroll backward: try disassembling from (view_ip - N) for several
            // candidate offsets and pick the stream that naturally lands on view_ip.
            int rows = -wheel;
            // Scan back far enough that we can find 'rows' instructions before view_ip.
            // Max x86 instruction = 15 bytes, so back up by rows*15 + some margin.
            int backtrack = rows * 15 + 30;
            if (backtrack > (int)view_ip) backtrack = (int)view_ip;
            uint16_t best_start = view_ip;  // fallback: don't move
            int best_lines = 0;
            // Try each possible start offset and see which one reaches view_ip exactly.
            for (int off = backtrack; off >= 1; --off) {
                uint16_t scan = view_ip - (uint16_t)off;
                int count = 0;
                bool hit = false;
                while (scan < view_ip && count < 256) {
                    uint8_t sb[15];
                    mem->read((cs_base + scan) & 0xFFFFF, sb, 15);
                    ZydisDecodedInstruction si;
                    ZydisDecodedOperand so[ZYDIS_MAX_OPERAND_COUNT];
                    uint16_t step = 1;
                    if (ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, sb, 15, &si, so)))
                        step = si.length;
                    scan += step;
                    ++count;
                }
                if (scan == view_ip && count >= rows) {
                    // Walk this stream again to find the address 'rows' instructions before view_ip.
                    scan = view_ip - (uint16_t)off;
                    int total = count;
                    int skip = total - rows;
                    for (int s = 0; s < skip; ++s) {
                        uint8_t sb[15];
                        mem->read((cs_base + scan) & 0xFFFFF, sb, 15);
                        ZydisDecodedInstruction si;
                        ZydisDecodedOperand so[ZYDIS_MAX_OPERAND_COUNT];
                        if (ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, sb, 15, &si, so)))
                            scan += si.length;
                        else
                            scan += 1;
                    }
                    if (count > best_lines) {
                        best_lines = count;
                        best_start = scan;
                    }
                }
            }
            view_ip = best_start;
        }
        disassemble_view();
    }

    // --- Render ---
    // Clamp cursor
    if (cursor_line < 0) cursor_line = 0;
    if (cursor_line >= DISASM_LINES) cursor_line = DISASM_LINES - 1;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < DISASM_LINES; ++i) {
        bool is_ip = ip_in_view_seg && (lines[i].addr == ip);
        bool is_cursor = !view_follow && (i == cursor_line);
        ImVec2 pos = ImGui::GetCursorScreenPos();
        float w = ImGui::GetContentRegionAvail().x;

        // Background: IP gets yellow fill, cursor gets cyan outline (can overlap)
        if (is_ip) {
            dl->AddRectFilled(
                ImVec2(pos.x - 4, pos.y),
                ImVec2(pos.x + w + 4, pos.y + line_h),
                IM_COL32(60, 60, 20, 220));
        }
        if (is_cursor) {
            dl->AddRect(
                ImVec2(pos.x - 4, pos.y),
                ImVec2(pos.x + w + 4, pos.y + line_h),
                IM_COL32(80, 180, 220, 200));
        }

        // Text color: IP = bright yellow, cursor = bright, default = dim
        ImVec4 col = is_ip     ? ImVec4(1.0f, 1.0f, 0.3f, 1.0f)
                   : is_cursor ? ImVec4(0.7f, 0.85f, 0.7f, 1.0f)
                   :             ImVec4(0.50f, 0.65f, 0.50f, 1.0f);
        ImGui::TextColored(col,
            "%04X:%04X  %-18s %s", view_cs, lines[i].addr,
            lines[i].hex, lines[i].text);
    }

    ImGui::End();
}

void DxState::render_memory_viewer() {
    ImGui::SetNextWindowBgAlpha(0.92f);

    if (!ImGui::Begin("Memory", &mem_view_open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        return;
    }

    // Address input: accepts "SSSS:OOOO" or "XXXXX" (linear)
    ImGui::SetNextItemWidth(120);
    if (ImGui::InputText("##addr", mem_addr_buf, sizeof(mem_addr_buf),
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
        unsigned seg = 0, off = 0;
        if (sscanf(mem_addr_buf, "%x:%x", &seg, &off) == 2)
            mem_view_addr = ((seg << 4) + off) & 0xFFFFF;
        else if (sscanf(mem_addr_buf, "%x", &off) == 1)
            mem_view_addr = off & 0xFFFFF;
    }
    ImGui::SameLine();
    // Quick-jump buttons
    if (cpu) {
        const uint16_t* r = cpu->regs16_ro();
        if (ImGui::Button("SS:SP")) {
            mem_view_addr = ((r[IC_8088::SS] << 4) + r[IC_8088::SP]) & 0xFFFFF;
            snprintf(mem_addr_buf, sizeof(mem_addr_buf), "%04X:%04X",
                     r[IC_8088::SS], r[IC_8088::SP]);
        }
        ImGui::SameLine();
        if (ImGui::Button("DS:SI")) {
            mem_view_addr = ((r[IC_8088::DS] << 4) + r[IC_8088::SI]) & 0xFFFFF;
            snprintf(mem_addr_buf, sizeof(mem_addr_buf), "%04X:%04X",
                     r[IC_8088::DS], r[IC_8088::SI]);
        }
        ImGui::SameLine();
        if (ImGui::Button("ES:DI")) {
            mem_view_addr = ((r[IC_8088::ES] << 4) + r[IC_8088::DI]) & 0xFFFFF;
            snprintf(mem_addr_buf, sizeof(mem_addr_buf), "%04X:%04X",
                     r[IC_8088::ES], r[IC_8088::DI]);
        }
        ImGui::SameLine();
        if (ImGui::Button("CS:IP")) {
            mem_view_addr = ((r[IC_8088::CS] << 4) + cpu->ip()) & 0xFFFFF;
            snprintf(mem_addr_buf, sizeof(mem_addr_buf), "%04X:%04X",
                     r[IC_8088::CS], cpu->ip());
        }
    }

    // Mouse wheel scrolling (1 row = 16 bytes)
    float wheel = ImGui::GetIO().MouseWheel;
    if (ImGui::IsWindowHovered() && wheel != 0.0f) {
        int delta = -(int)wheel * MEM_COLS;
        mem_view_addr = (mem_view_addr + delta) & 0xFFFFF;
    }

    ImGui::Separator();

    // Header
    ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
        "         00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F  ASCII");

    // Rows
    for (int row = 0; row < MEM_ROWS; ++row) {
        uint32_t row_addr = (mem_view_addr + row * MEM_COLS) & 0xFFFFF;
        uint8_t data[16];
        mem->read(row_addr, data, MEM_COLS);

        char hex[64];
        int p = 0;
        for (int i = 0; i < 16; ++i) {
            if (i == 8) hex[p++] = ' ';
            p += snprintf(hex + p, sizeof(hex) - p, "%02X ", data[i]);
        }

        char ascii[17];
        for (int i = 0; i < 16; ++i)
            ascii[i] = (data[i] >= 0x20 && data[i] < 0x7F) ? (char)data[i] : '.';
        ascii[16] = '\0';

        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f),
            "%05X  %s %s", row_addr, hex, ascii);
    }

    ImGui::End();
}

void DxState::render_bus_analyzer() {
    const auto& bp = *bus_probe;
    const Level* L = SignalPool::levels;

    // Helper: read N contiguous levels as hex value (High=1 bit set)
    auto bus_hex = [&](int base, int n) -> uint32_t {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i)
            if (L[base + i] == Level::High) v |= (1u << i);
        return v;
    };
    // Helper: signal level as char
    auto lch = [&](int idx) -> char {
        Level v = L[idx];
        return v == Level::High ? 'H' : v == Level::Low ? 'L' : 'Z';
    };
    // Helper: active-low signal as colored text
    auto active_low = [&](const char* name, int idx) {
        Level v = L[idx];
        bool active = (v == Level::Low);
        ImVec4 col = active ? ImVec4(1.0f, 0.4f, 0.4f, 1.0f) : ImVec4(0.5f, 0.5f, 0.5f, 1.0f);
        ImGui::TextColored(col, "%s=%c", name, lch(idx));
    };

    ImGui::SetNextWindowBgAlpha(0.92f);

    if (!ImGui::Begin("Bus Analyzer", &bus_view_open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        return;
    }

    ImVec4 grn = ImVec4(0.4f, 1.0f, 0.4f, 1.0f);
    ImVec4 dim = ImVec4(0.5f, 0.5f, 0.5f, 1.0f);
    ImVec4 yel = ImVec4(1.0f, 1.0f, 0.3f, 1.0f);
    ImVec4 red = ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
    ImVec4 cyn = ImVec4(0.4f, 1.0f, 1.0f, 1.0f);

    // Address/data buses
    uint32_t la_val = bus_hex(bp.la, 20);
    uint32_t ad_val = bus_hex(bp.ad, 8);
    uint32_t d_val  = bus_hex(bp.d, 8);
    uint32_t xd_val = bus_hex(bp.xd, 8);
    uint32_t md_val = bus_hex(bp.md, 8);

    // --- Summary line: decode bus cycle type ---
    {
        // S2 S1 S0 decode (active-low pins: L on pin = 0 in value)
        //  0  0  0 = INTA       0  0  1 = IOR
        //  0  1  0 = IOW        0  1  1 = HALT
        //  1  0  0 = FETCH      1  0  1 = MEMR
        //  1  1  0 = MEMW       1  1  1 = passive
        int s2 = (L[bp.s2] == Level::Low) ? 0 : 1;
        int s1 = (L[bp.s1] == Level::Low) ? 0 : 1;
        int s0 = (L[bp.s0] == Level::Low) ? 0 : 1;
        int code = (s2 << 2) | (s1 << 1) | s0;
        static const char* cycle_names[] = {
            "INTA", "IOR", "IOW", "HALT", "FETCH", "MEMR", "MEMW", "---"
        };
        const char* cycle = cycle_names[code];
        bool is_read = (code == 1 || code == 4 || code == 5);  // IOR, FETCH, MEMR
        bool is_write = (code == 2 || code == 6);               // IOW, MEMW
        bool is_active = (code < 7);

        if (is_active) {
            uint8_t data = is_read ? (uint8_t)d_val : (uint8_t)d_val;
            ImGui::TextColored(cyn, "%s  %05X  D=%02X", cycle, la_val, data);
            if (is_read) {
                ImGui::SameLine();
                ImGui::TextColored(cyn, " (reading)");
            } else if (is_write) {
                ImGui::SameLine();
                ImGui::TextColored(red, " (writing)");
            }
        } else {
            bool dma_owns = L[bp.aen_brd] == Level::High;
            ImGui::TextColored(dim, "%s  %s", dma_owns ? "DMA owns bus" : "idle", cycle);
        }
        ImGui::Separator();
    }

    // Last completed bus transaction (from CPU)
    if (cpu) {
        static const char* tx_names[] = {
            "INTA", "IOR", "IOW", "HALT", "FETCH", "MEMR", "MEMW", "---"
        };
        auto& tx = cpu->last_bus_tx();
        ImGui::TextColored(yel, "Last: %-5s [%05X] = %02X",
                           tx_names[tx.type & 7], tx.addr, tx.data);
        ImGui::Separator();
    }

    ImGui::TextColored(grn, "LA[19:0]=%05X   AD[7:0]=%02X", la_val, ad_val);
    ImGui::TextColored(grn, " D[7:0] =%02X     XD[7:0]=%02X    MD[7:0]=%02X", d_val, xd_val, md_val);

    ImGui::Separator();

    // 8288 bus control
    ImGui::Text("8288:");
    ImGui::SameLine(); active_low("~MEMR", bp.memr);
    ImGui::SameLine(); active_low("~MEMW", bp.memw);
    ImGui::SameLine(); active_low("~IOR", bp.ior);
    ImGui::SameLine(); active_low("~IOW", bp.iow);

    ImGui::Text("     ");
    ImGui::SameLine(); active_low("ALE", bp.ale);   // active high actually
    ImGui::SameLine(); active_low("~DEN", bp.den);
    ImGui::SameLine();
    ImGui::TextColored(dim, "DT/~R=%c", lch(bp.dtr));

    ImGui::Separator();

    // CPU status
    ImGui::Text("CPU: ");
    ImGui::SameLine();
    ImGui::TextColored(grn, "~S2=%c ~S1=%c ~S0=%c", lch(bp.s2), lch(bp.s1), lch(bp.s0));
    ImGui::SameLine();
    ImGui::TextColored(dim, " READY=%c", lch(bp.ready));

    ImGui::Separator();

    // DMA
    bool hrq_active = L[bp.hrq] == Level::High;
    bool holda_active = L[bp.holda] == Level::High;
    bool aen_active = L[bp.aen_brd] == Level::High;
    ImGui::TextColored(hrq_active ? yel : dim, "HRQ=%c", lch(bp.hrq));
    ImGui::SameLine();
    ImGui::TextColored(holda_active ? yel : dim, "HOLDA=%c", lch(bp.holda));
    ImGui::SameLine();
    ImGui::TextColored(aen_active ? yel : dim, "AEN_BRD=%c", lch(bp.aen_brd));
    ImGui::SameLine();
    active_low("~AEN", bp.aen_bar);

    ImGui::Text("DRQ: %c%c%c%c  ~DACK: %c%c%c%c",
        lch(bp.drq0), lch(bp.drq1), lch(bp.drq2), lch(bp.drq3),
        lch(bp.dack0), lch(bp.dack1), lch(bp.dack2), lch(bp.dack3));

    ImGui::Separator();

    // Interrupts
    ImGui::TextColored(L[bp.intr] == Level::High ? yel : dim, "INTR=%c", lch(bp.intr));
    ImGui::SameLine();
    ImGui::TextColored(L[bp.nmi] == Level::High ? yel : dim, "NMI=%c", lch(bp.nmi));
    ImGui::SameLine();
    ImGui::TextColored(dim, "CLK=%c  RESET=%c", lch(bp.clk), lch(bp.reset));

    ImGui::End();
}

void DxState::render_system_window() {
    if (!ImGui::Begin("System", &system_open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        return;
    }

    ImVec4 grn = ImVec4(0.4f, 1.0f, 0.4f, 1.0f);
    ImVec4 dim = ImVec4(0.6f, 0.6f, 0.6f, 1.0f);
    ImVec4 red = ImVec4(1.0f, 0.4f, 0.4f, 1.0f);

    // --- Machine info ---
    ImGui::TextColored(grn, "IBM PC 5150");
    ImGui::TextColored(dim, "Model B (64KB-256KB System Board)");
    ImGui::TextColored(dim, "CPU: Intel 8088 @ %.2f MHz", effective_mhz);
    int total_kb = 256 + sys_info.expansion_kb;
    if (sys_info.expansion_kb > 0)
        ImGui::TextColored(dim, "RAM: %d KB (256 KB planar + %d KB expansion)", total_kb, sys_info.expansion_kb);
    else
        ImGui::TextColored(dim, "RAM: 256 KB planar DRAM");
    ImGui::TextColored(dim, "Display: %s", ega ? "EGA" : cga ? "CGA" : "MDA");

    // Start/Pause, and how much of the machine is still interpreted: an
    // ordering runs in the interpreter until its compiled pass is linked.
    if (scheduler) {
        bool paused = scheduler->is_paused();
        float btn_w = ImGui::CalcTextSize("Start").x + ImGui::GetStyle().FramePadding.x * 2;
        if (paused) {
            if (ImGui::Button("Start", ImVec2(btn_w, 0))) scheduler->resume();
        } else {
            if (ImGui::Button("Pause", ImVec2(btn_w, 0))) scheduler->pause();
        }
        ImGui::SameLine();
        if (paused)
            ImGui::TextColored(dim, "paused");
        else if (interp_pct >= 0.05)
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "%.1f%% interpreted", interp_pct);
        else
            ImGui::TextColored(dim, "compiled");
    }

    // ROM set selector -- picking a different set swaps the chips and
    // power-cycles the machine (chip swap on a live board is bad form).
    if (!sys_info.rom_sets.empty()) {
        ImGui::TextColored(dim, "ROM:");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
        int cur = sys_info.rom_set;
        if (ImGui::BeginCombo("##romset", sys_info.rom_sets[cur].c_str())) {
            for (int i = 0; i < (int)sys_info.rom_sets.size(); ++i) {
                if (ImGui::Selectable(sys_info.rom_sets[i].c_str(), i == cur) &&
                    i != cur && renderer_owner) {
                    renderer_owner->rom_set_choice_ = i;
                    renderer_owner->rom_change_requested_.store(true, std::memory_order_release);
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Swap BIOS ROMs and cold-boot the machine.");
    }

    // --- Monitor (texture-based rasterizers: CGA, EGA) ---
    if (cga || ega) {
        ImGui::Separator();
        ImGui::TextColored(grn, "Monitor");
        // Composite NTSC decode is CGA-only (needs the RGBI dot stream).
        if (cga) {
            if (ImGui::Checkbox("Composite mode", &composite_mode)) {
                spdlog::info("[System] CGA composite mode {}", composite_mode ? "ON" : "OFF");
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Simulate an NTSC composite monitor.\n"
                                  "Color bleed and hi-res text artifact colors.");
            if (composite_mode) {
                ImGui::TextColored(dim, "mode=%02X -> %s",
                    cga->mode_register(),
                    comp_grayscale ? "grayscale (BW bit)" : "color");
            }
        }
        ImGui::Checkbox("CRT scaler", &crt_scaler);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Scanline beam + aperture grille phosphor mask.\n"
                              "Mask scales with output resolution (4K-aware).");
        if (bezel_loaded) {
            ImGui::Checkbox("Bezel monitor (fullscreen only)", &bezel_mode);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Cycles-baked IBM 5151 bezel composite:\n"
                                  "warped tube, measured glow spill, LED.\n"
                                  "Active only after Alt+Enter.");
            if (bezel_mode && ImGui::TreeNode("Bezel adjustment")) {
                ImGui::Checkbox("Power", &bz_power);
                ImGui::SliderFloat("H size", &bz_hsize, 0.70f, 1.30f, "%.3f");
                ImGui::SliderFloat("V size", &bz_vsize, 0.70f, 1.30f, "%.3f");
                ImGui::SliderFloat("H center", &bz_hpos, -0.12f, 0.12f, "%+.3f");
                ImGui::SliderFloat("V center", &bz_vpos, -0.12f, 0.12f, "%+.3f");
                ImGui::SliderFloat("Brightness", &bz_bright, 0.0f, 0.25f, "%.3f");
                ImGui::SliderFloat("Contrast", &bz_contrast, 0.2f, 2.5f, "%.2f");
                ImGui::SliderFloat("Screen gain", &bz_gain, 0.2f, 4.0f, "%.2f");
                ImGui::SliderFloat("Glow spill", &bz_glow, 0.0f, 3.0f, "%.2f");
                ImGui::SliderFloat("HV droop", &bz_hv_droop, 0.0f, 2.0f, "%.2f");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("High-voltage rail drooping under beam load:\n"
                                      "bright pictures swell, dim, and bloom, then\n"
                                      "settle over a few hundred ms as the supply\n"
                                      "recovers. 0 = perfectly regulated supply.");
                ImGui::SliderFloat("Phosphor", &bz_persist, 0.1f, 6.0f, "%.2fx");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("P22 phosphor persistence. 1.0 = spec decay\n"
                                      "(blue fastest, green slowest -- moving edges\n"
                                      "trail green). Softens single-field events the\n"
                                      "way real phosphor does, instead of the hard\n"
                                      "strobe a sample-and-hold LCD would show.");
                ImGui::SliderFloat("V-hold", &bz_vhold, 50.0f, 59.92f, "%.2f Hz");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Vertical oscillator free-run rate. Below the\n"
                                      "59.92 Hz field rate the picture rolls up into\n"
                                      "lock on a mode change (like a real 5153); at\n"
                                      "59.92 it snaps instantly. Too low = perpetual\n"
                                      "roll, the classic misadjusted-V-hold look.");
                ImGui::SliderFloat("Bench light", &bz_bench, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Zoom", &bz_zoom, 1.0f, 1.4f, "%.3f");
                ImGui::TreePop();
            }
        } else {
            ImGui::TextColored(dim, "Bezel pack not found (crt_composite)");
        }
        ImGui::TextColored(dim, "Alt+Enter: fullscreen");
    }

    // --- ISA Expansion Slots ---
    ImGui::Separator();
    ImGui::TextColored(grn, "ISA Slots");
    for (int i = 0; i < 5; i++) {
        const auto& slot = sys_info.slots[i];
        if (!slot.ref.empty()) {
            if (!slot.card.empty())
                ImGui::TextColored(dim, "  %s: %s", slot.ref.c_str(), slot.card.c_str());
            else
                ImGui::TextColored(dim, "  %s: (empty)", slot.ref.c_str());
        }
    }

    // --- Reset ---
    ImGui::Separator();
    if (clk_gen) {
        if (ImGui::Button("Reset"))
            confirm_reset = true;

        // Molly guard: Reset confirmation
        if (confirm_reset)
            ImGui::OpenPopup("Confirm Reset");
        if (ImGui::BeginPopupModal("Confirm Reset", nullptr,
                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::TextColored(red, "Are you sure you want to reset?");
            ImGui::Text("This pulses the RESET line.");
            ImGui::Separator();
            if (ImGui::Button("Yes, Reset", ImVec2(140, 0))) {
                spdlog::info("[System] Reset requested by user");
                if (scheduler) scheduler->resume();
                clk_gen->psu_reset();
                confirm_reset = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(140, 0))) {
                confirm_reset = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }

    // --- Save / Load State ---
    ImGui::Separator();
    ImGui::TextColored(grn, "Save State");
    if (ImGui::Button("Save State")) {
        was_running_before_save = scheduler && !scheduler->is_paused();
        if (was_running_before_save) scheduler->pause();
        save_pending = true;  // executes next frame after clock thread parks
    }
    ImGui::SameLine();
    if (ImGui::Button("Load State") && renderer_owner) {
        nfdchar_t* out = nullptr;
        nfdresult_t result = NFD_OpenDialog("b51", "saves", &out);
        if (result == NFD_OKAY && out) {
            renderer_owner->load_path_ = out;
            renderer_owner->load_requested_.store(true, std::memory_order_release);
            free(out);
        }
    }

    ImGui::Separator();
    ImGui::TextColored(grn, "Floppy Drives");

    // --- Drive A: ---
    auto drive_row = [&](const char* label, int drive_idx, std::string& path, float& screen_y) {
        // Store screen Y for drop targeting
        screen_y = ImGui::GetCursorScreenPos().y;

        // Highlight row when dragging a file over this drive
        bool highlight = (drop_target_drive == drive_idx);
        if (highlight) {
            ImVec2 pos = ImGui::GetCursorScreenPos();
            float w = ImGui::GetContentRegionAvail().x;
            float h = ImGui::GetTextLineHeightWithSpacing();
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(pos.x - 4, pos.y),
                ImVec2(pos.x + w + 4, pos.y + h),
                IM_COL32(40, 80, 40, 180));
        }

        ImGui::Text("%s", label);
        ImGui::SameLine();

        // Truncate display path to filename
        std::string display = path.empty() ? "(empty)" : path;
        size_t slash = display.find_last_of("/\\");
        if (slash != std::string::npos) display = display.substr(slash + 1);
        if (display.size() > 30) display = "..." + display.substr(display.size() - 27);

        ImGui::TextColored(highlight ? ImVec4(1,1,0,1) : (path.empty() ? dim : grn), "%s", display.c_str());

        ImGui::SameLine();
        char btn_id[16];
        snprintf(btn_id, sizeof(btn_id), "...##%s", label);
        if (ImGui::Button(btn_id)) {
            nfdchar_t* out = nullptr;
            nfdresult_t result = NFD_OpenDialog("img", nullptr, &out);
            if (result == NFD_OKAY && out) {
                path = out;
                free(out);
                spdlog::info("[System] {} = {}", label, path);
            }
        }
        ImGui::SameLine();
        char eject_id[16];
        snprintf(eject_id, sizeof(eject_id), "Eject##%s", label);
        if (ImGui::Button(eject_id)) {
            path.clear();
            spdlog::info("[System] {} ejected", label);
        }
    };

    drive_row("A:", 0, drive_a_path, drive_a_screen_y);
    drive_row("B:", 1, drive_b_path, drive_b_screen_y);

    // Hot-swap drives
    auto swap_drive = [&](int drive_idx, std::string& path, std::string& loaded, const char* label) {
        if (!fdc || path == loaded) return;
        loaded = path;
        if (path.empty()) {
            fdc->load_image({}, 9, 2, drive_idx);
            spdlog::info("[System] Drive {}: ejected", label);
        } else {
            std::ifstream f(path, std::ios::binary | std::ios::ate);
            if (f) {
                auto sz = f.tellg();
                std::vector<uint8_t> img(static_cast<size_t>(sz));
                f.seekg(0);
                f.read(reinterpret_cast<char*>(img.data()), sz);
                int spt = 9, hds = 2;
                if (sz > 400000) { spt = 15; hds = 2; }
                if (sz > 1300000) { spt = 18; hds = 2; }
                fdc->load_image(std::move(img), spt, hds, drive_idx);
                spdlog::info("[System] Drive {}: loaded {} ({} bytes, {}spt/{}hd)",
                             label, path, (int)sz, spt, hds);
            } else {
                spdlog::warn("[System] Drive {}: failed to open {}", label, path);
            }
        }
    };
    swap_drive(0, drive_a_path, drive_a_loaded, "A:");
    swap_drive(1, drive_b_path, drive_b_loaded, "B:");

    ImGui::Separator();
    ImGui::TextColored(dim, "Drop .img files onto drive labels to mount.");

    ImGui::End();
}

void DxState::render_cga_debug() {
    ImGui::SetNextWindowSize(ImVec2(800, 600), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("CGA Debug", &cga_debug_open, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::End();
        return;
    }

    ImVec4 grn = ImVec4(0.4f, 1.0f, 0.4f, 1.0f);
    ImVec4 cyn = ImVec4(0.4f, 1.0f, 1.0f, 1.0f);
    ImVec4 yel = ImVec4(1.0f, 1.0f, 0.4f, 1.0f);
    ImVec4 dim = ImVec4(0.6f, 0.6f, 0.6f, 1.0f);

    // --- CRTC Register State ---
    const uint8_t* r = cga->crtc_regs();
    uint8_t mode = cga->mode_register();
    uint8_t color = cga->color_register();

    if (ImGui::CollapsingHeader("CRTC Registers", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Columns(4, "crtc_regs", true);
        ImGui::TextColored(grn, "R0  H Total");     ImGui::NextColumn();
        ImGui::Text("%3d", r[0]);                     ImGui::NextColumn();
        ImGui::TextColored(grn, "R1  H Displayed");  ImGui::NextColumn();
        ImGui::Text("%3d", r[1]);                     ImGui::NextColumn();

        ImGui::TextColored(grn, "R2  H Sync Pos");  ImGui::NextColumn();
        ImGui::Text("%3d", r[2]);                     ImGui::NextColumn();
        ImGui::TextColored(grn, "R3  Sync Width");   ImGui::NextColumn();
        ImGui::Text("%3d (H:%d)", r[3], r[3] & 0xF); ImGui::NextColumn();

        ImGui::TextColored(grn, "R4  V Total");      ImGui::NextColumn();
        ImGui::Text("%3d", r[4] & 0x7F);             ImGui::NextColumn();
        ImGui::TextColored(grn, "R5  V Adjust");     ImGui::NextColumn();
        ImGui::Text("%3d", r[5] & 0x1F);             ImGui::NextColumn();

        ImGui::TextColored(grn, "R6  V Displayed");  ImGui::NextColumn();
        ImGui::Text("%3d", r[6] & 0x7F);             ImGui::NextColumn();
        ImGui::TextColored(grn, "R7  V Sync Pos");   ImGui::NextColumn();
        ImGui::Text("%3d", r[7] & 0x7F);             ImGui::NextColumn();

        ImGui::TextColored(grn, "R8  Interlace");    ImGui::NextColumn();
        ImGui::Text("%3d", r[8]);                     ImGui::NextColumn();
        ImGui::TextColored(grn, "R9  Max Scanline"); ImGui::NextColumn();
        ImGui::Text("%3d", r[9] & 0x1F);             ImGui::NextColumn();

        ImGui::TextColored(grn, "R12:13 Start Addr");ImGui::NextColumn();
        ImGui::Text("0x%04X", (r[12] << 8) | r[13]); ImGui::NextColumn();
        ImGui::TextColored(grn, "R14:15 Cursor");    ImGui::NextColumn();
        ImGui::Text("0x%04X", (r[14] << 8) | r[15]); ImGui::NextColumn();
        ImGui::Columns(1);
    }

    // --- Mode & Color ---
    if (ImGui::CollapsingHeader("Mode / Color", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::TextColored(cyn, "Mode 0x%02X:", mode);
        ImGui::SameLine();
        if (mode & 0x01) ImGui::TextColored(yel, "+HRES "); else ImGui::TextColored(dim, "-hres ");
        ImGui::SameLine();
        if (mode & 0x02) ImGui::TextColored(yel, "+GFX ");  else ImGui::TextColored(dim, "-gfx ");
        ImGui::SameLine();
        if (mode & 0x04) ImGui::TextColored(yel, "+BW ");   else ImGui::TextColored(dim, "-bw ");
        ImGui::SameLine();
        if (mode & 0x08) ImGui::TextColored(yel, "+EN ");   else ImGui::TextColored(dim, "-en ");
        ImGui::SameLine();
        if (mode & 0x10) ImGui::TextColored(yel, "+1BPP "); else ImGui::TextColored(dim, "-1bpp ");
        ImGui::SameLine();
        if (mode & 0x20) ImGui::TextColored(yel, "+BLINK"); else ImGui::TextColored(dim, "-blink");

        ImGui::TextColored(cyn, "Color 0x%02X:", color);
        ImGui::SameLine();
        ImGui::Text("Border=%d  Palette=%d  Bright=%d",
                     color & 0xF, (color >> 5) & 1, (color >> 4) & 1);
    }

    // Per-scanline state (used by frame buffer hover below).
    const auto* sl = cga->scanline_regs();

    ImGui::TextColored(dim, "Active start: scanline %d", cga->active_start_scanline());

    // --- Full Frame Texture ---
    if (ImGui::CollapsingHeader("Frame Buffer (912x262)", ImGuiTreeNodeFlags_DefaultOpen)) {
        // Zoom controls
        ImGui::SliderFloat("Zoom", &cga_zoom, 0.5f, 8.0f, "%.1fx");

        // Get the output texture SRV from the rasterizer
        auto* srv = rasterizer ? rasterizer->output_srv() : nullptr;
        if (srv) {
            // CGA pixel aspect ratio: the CRT displays 912x262 dots in 4:3.
            // PAR = (912/262) / (4/3) = 2.614.  Each dot is ~2.6x taller than wide.
            static constexpr float PAR = (912.0f / 262.0f) / (4.0f / 3.0f);
            float tex_w = CgaRasterizer::OUT_W * cga_zoom;
            float tex_h = CgaRasterizer::OUT_H * cga_zoom * PAR;

            // Scrollable child region for panning
            ImVec2 avail = ImGui::GetContentRegionAvail();
            ImGui::BeginChild("CGA_Frame", ImVec2(avail.x, avail.y - 80), true,
                              ImGuiWindowFlags_HorizontalScrollbar);

            ImVec2 cursor = ImGui::GetCursorScreenPos();
            ImGui::Image((ImTextureID)srv, ImVec2(tex_w, tex_h));

            // --- Beam position overlay (electron gun indicator) ---
            {
                uint32_t beam_sl = cga->beam_scanline();
                uint32_t beam_hcc = cga->beam_hcc();
                uint32_t beam_dot = cga->beam_dot();
                bool hires = (cga->mode_register() & 0x01) ||
                             (cga->mode_register() & 0x10);
                uint32_t dpc = hires ? 8 : 16;
                float bx = (float)(beam_hcc * dpc + beam_dot) * cga_zoom;
                float by = (float)beam_sl * cga_zoom * PAR;

                ImDrawList* dl = ImGui::GetWindowDrawList();
                float cx = cursor.x + bx;
                float cy = cursor.y + by;
                float arm = 12.0f;  // crosshair arm length in screen pixels

                // Bright magenta crosshair + center dot
                ImU32 col = IM_COL32(255, 0, 255, 255);
                dl->AddLine(ImVec2(cx - arm, cy), ImVec2(cx + arm, cy), col, 1.5f);
                dl->AddLine(ImVec2(cx, cy - arm), ImVec2(cx, cy + arm), col, 1.5f);
                dl->AddCircleFilled(ImVec2(cx, cy), 3.0f, col);

                // Infer port 3DA status from beam state
                const uint8_t* cr = cga->crtc_regs();
                uint8_t status_3da = 0;
                if (beam_hcc >= cr[ISA_CGA::CRTC_HDISPLAYED] ||
                    cga->beam_vcc() >= cr[ISA_CGA::CRTC_VDISPLAYED])
                    status_3da |= 0x01;
                if (cga->beam_in_vsync())
                    status_3da |= 0x08;

                // Label with scanline/HCC and 3DA value
                char beam_label[96];
                snprintf(beam_label, sizeof(beam_label),
                         "SL:%u HCC:%u VCC:%u DOT:%u  3DA=%02Xh%s%s",
                         beam_sl, beam_hcc, cga->beam_vcc(), beam_dot,
                         status_3da,
                         (status_3da & 0x01) ? " ~DE" : " DE",
                         (status_3da & 0x08) ? " VSYNC" : "");
                dl->AddText(ImVec2(cx + 6, cy - 14), col, beam_label);
            }

            // Hover info: show scanline data at mouse position
            if (ImGui::IsItemHovered()) {
                ImVec2 mouse = ImGui::GetMousePos();
                int mx = (int)((mouse.x - cursor.x) / cga_zoom);
                int my = (int)((mouse.y - cursor.y) / (cga_zoom * PAR));
                if (mx >= 0 && mx < CgaRasterizer::OUT_W &&
                    my >= 0 && my < CgaRasterizer::OUT_H) {
                    const auto& s = sl[my];

                    // Compute beam position info
                    uint32_t h_total_chars = (r[0] > 0) ? r[0] + 1 : 114;
                    uint32_t char_w = 912 / h_total_chars;
                    if (char_w == 0) char_w = 8;
                    // Canvas anchored at HSYNC start: active begins after
                    // hsync + back porch = (R0+1 - R2) chars.
                    uint32_t left_dots = (h_total_chars - s.hsync_pos) * char_w;

                    int active_x = mx - (int)left_dots;
                    int char_col = (active_x >= 0) ? active_x / (int)char_w : -1;

                    ImGui::BeginTooltip();
                    ImGui::Text("Dot: %d  Scanline: %d", mx, my);
                    ImGui::Separator();
                    ImGui::TextColored(grn, "VCC=%d  RA=%d  MA=0x%04X", s.vcc, s.ra, s.ma);
                    ImGui::TextColored(cyn, "Mode=0x%02X  Color=0x%02X", s.mode, s.color);
                    ImGui::TextColored(yel, "H_Disp=%d  V_Disp=%d", s.h_displayed, s.v_displayed);
                    ImGui::TextColored(dim, "HSync=%d+%d  HTotal=%d",
                                       s.hsync_pos, s.hsync_width, r[0]);
                    if (char_col >= 0 && char_col < (int)s.h_displayed) {
                        // Read from the VRAM row captured in the scanline buffer
                        const uint8_t* row = reinterpret_cast<const uint8_t*>(s.vram_row);
                        if (s.mode & 0x02) {
                            // Graphics mode
                            ImGui::TextColored(grn, "Active px=%d  byte[%d]=0x%02X",
                                               active_x, active_x / 8,
                                               row[active_x / 8]);
                        } else {
                            // Text mode
                            uint8_t ch = row[char_col * 2];
                            uint8_t attr = row[char_col * 2 + 1];
                            ImGui::TextColored(grn, "Col=%d  Char=0x%02X '%c'  Attr=0x%02X",
                                               char_col, ch,
                                               (ch >= 32 && ch < 127) ? ch : '.',
                                               attr);
                            ImGui::TextColored(dim, "  FG=%d  BG=%d", attr & 0xF, (attr >> 4) & 0xF);
                        }
                    } else {
                        ImGui::TextColored(dim, "Overscan/Blank (col=%d)", char_col);
                    }
                    ImGui::EndTooltip();
                }
            }

            ImGui::EndChild();
        } else {
            ImGui::TextColored(dim, "(no CGA output texture available)");
        }
    }

    ImGui::End();
}

void DxState::present() {
    // Documented 11on12 frame order: release the wrapped back buffer (this
    // transitions it to PRESENT), flush the D3D11 context so its command list
    // reaches the shared queue, then Present.
    if (frame_acquired) {
        ID3D11Resource* res[] = { wrapped_bb[frame_index].Get() };
        device11on12->ReleaseWrappedResources(res, 1);
        frame_acquired = false;
    }
    ctx->Flush();

    swapChain->Present(1, 0);

    // Acquire whatever buffer the swap chain flipped to for the next frame.
    begin_frame();
}

// Alt+Enter: borderless fullscreen on the window's current monitor.
void DxState::toggle_fullscreen() {
    fullscreen = !fullscreen;
    if (fullscreen) {
        saved_style = GetWindowLongW(hwnd, GWL_STYLE);
        GetWindowPlacement(hwnd, &saved_placement);
        MONITORINFO mi = { sizeof(mi) };
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP,
                     mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED);
        spdlog::info("[Renderer] Fullscreen ON ({}x{})",
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top);
    } else {
        SetWindowLongW(hwnd, GWL_STYLE, saved_style);
        SetWindowPlacement(hwnd, &saved_placement);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        spdlog::info("[Renderer] Fullscreen OFF");
    }
}

// Deferred WM_SIZE: resize swap chain between frames (RTV must be unbound).
void DxState::apply_resize() {
    if (!resize_pending) return;
    resize_pending = false;
    int w = resize_w, h = resize_h;
    if (!swapChain || w <= 0 || h <= 0 || (w == winW && h == winH)) return;

    // Nothing may reference the back buffers when ResizeBuffers runs: drop the
    // rasterizer's D2D target first, then our 11on12 wrappers and RTVs.
    if (rasterizer) rasterizer->release_backbuffer_refs();
    release_backbuffer_rtv();
    HRESULT hr = swapChain->ResizeBuffers(kBackBufferCount, w, h,
                                          DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        spdlog::error("[Renderer] ResizeBuffers failed: 0x{:08X}", (unsigned)hr);
        return;
    }
    if (!create_backbuffer_rtv()) return;

    winW = w; winH = h;
    cellW = (float)w / MDA_COLS;
    cellH = (float)h / MDA_ROWS;

    // D2D rasterizers (MDA) render into views of the old back buffer --
    // rebuild them against the new one.
    if (rasterizer && rasterizer->uses_d2d()) {
        RenderContext rc = { device.Get(), ctx.Get(), winW, winH, cellW, cellH };
        rasterizer->init(rc);
    }
}

// ========================================================================
// Window
// ========================================================================

static TestKeyboard* s_kbd = nullptr;  // set by render_loop before window creation

// ---- Mouse capture (Ctrl+Alt toggles; never click-to-capture, clicks
// belong to ImGui). While captured: cursor hidden and clipped to the
// window, recentered every frame, relative deltas + buttons fed to the
// serial mouse; all mouse messages are swallowed so the UI stays inert.
static SerialMouse* s_mouse = nullptr;   // set by render_loop
static bool s_mouse_cap = false;
static uint8_t s_mbtn_prev = 0;
static std::wstring s_base_title;

static void set_mouse_capture(HWND hwnd, bool on) {
    if (s_mouse_cap == on)
        return;
    s_mouse_cap = on;
    if (on) {
        RECT r;
        GetClientRect(hwnd, &r);
        POINT tl{ r.left, r.top }, br{ r.right, r.bottom };
        ClientToScreen(hwnd, &tl);
        ClientToScreen(hwnd, &br);
        RECT clip{ tl.x, tl.y, br.x, br.y };
        ClipCursor(&clip);
        ShowCursor(FALSE);
        SetCursorPos((tl.x + br.x) / 2, (tl.y + br.y) / 2);
    } else {
        ClipCursor(nullptr);
        ShowCursor(TRUE);
    }
    std::wstring t = s_base_title;
    if (on)
        t += L"  [mouse captured -- Ctrl+Alt releases]";
    SetWindowTextW(hwnd, t.c_str());
    // Clear guest modifier state: the toggle chord delivered make codes
    // for Ctrl/Alt to the emulated keyboard; make sure it sees releases.
    if (s_kbd) {
        s_kbd->inject_key(0x1D | 0x80);  // Ctrl break
        s_kbd->inject_key(0x38 | 0x80);  // Alt break
    }
}

// Per-frame while captured: recenter the host cursor and feed the
// accumulated delta + live buttons to the serial mouse.
static void pump_mouse_capture(HWND hwnd) {
    if (!s_mouse_cap || !s_mouse)
        return;
    RECT r;
    GetClientRect(hwnd, &r);
    POINT tl{ 0, 0 };
    ClientToScreen(hwnd, &tl);
    int cx = tl.x + r.right / 2;
    int cy = tl.y + r.bottom / 2;
    POINT p;
    GetCursorPos(&p);
    int dx = p.x - cx, dy = p.y - cy;
    uint8_t btn = (uint8_t)(((GetAsyncKeyState(VK_LBUTTON) & 0x8000) ? 1 : 0) |
                            ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) ? 2 : 0));
    if (dx || dy || btn != s_mbtn_prev) {
        s_mouse->host_update(dx, dy, (btn & 1) != 0, (btn & 2) != 0);
        s_mbtn_prev = btn;
    }
    if (dx || dy)
        SetCursorPos(cx, cy);
}
static DxState* s_dx = nullptr;       // for drop handler

// OLE IDropTarget for live drag highlighting + drop onto drive rows.
class DropTarget : public IDropTarget {
    LONG ref_ = 1;
    HWND hwnd_;
    bool has_files(IDataObject* obj) {
        FORMATETC fmt = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        return obj->QueryGetData(&fmt) == S_OK;
    }
    int drive_from_y(float y) {
        if (!s_dx || s_dx->drive_b_screen_y <= 0) return 0;
        float dist_a = std::abs(y - s_dx->drive_a_screen_y);
        float dist_b = std::abs(y - s_dx->drive_b_screen_y);
        return (dist_b < dist_a) ? 1 : 0;
    }
public:
    DropTarget(HWND hwnd) : hwnd_(hwnd) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override { auto r = InterlockedDecrement(&ref_); if (!r) delete this; return r; }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* obj, DWORD, POINTL pt, DWORD* effect) override {
        if (!has_files(obj)) { *effect = DROPEFFECT_NONE; return S_OK; }
        *effect = DROPEFFECT_COPY;
        if (s_dx) {
            s_dx->system_open = true;
            POINT cp = { pt.x, pt.y };
            ScreenToClient(hwnd_, &cp);
            s_dx->drop_target_drive = drive_from_y((float)cp.y);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* effect) override {
        *effect = DROPEFFECT_COPY;
        if (s_dx) {
            POINT cp = { pt.x, pt.y };
            ScreenToClient(hwnd_, &cp);
            s_dx->drop_target_drive = drive_from_y((float)cp.y);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (s_dx) s_dx->drop_target_drive = -1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* obj, DWORD, POINTL pt, DWORD* effect) override {
        *effect = DROPEFFECT_NONE;
        if (!has_files(obj) || !s_dx) return S_OK;

        POINT cp = { pt.x, pt.y };
        ScreenToClient(hwnd_, &cp);
        int drive = drive_from_y((float)cp.y);

        FORMATETC fmt = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM stg;
        if (SUCCEEDED(obj->GetData(&fmt, &stg))) {
            HDROP hDrop = (HDROP)stg.hGlobal;
            wchar_t path[MAX_PATH];
            if (DragQueryFileW(hDrop, 0, path, MAX_PATH)) {
                char utf8[MAX_PATH * 3];
                WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
                auto& target = (drive == 1) ? s_dx->drive_b_path : s_dx->drive_a_path;
                const char* label = (drive == 1) ? "B:" : "A:";
                target = utf8;
                spdlog::info("[System] Drop -> {} {}", label, target);
            }
            ReleaseStgMedium(&stg);
            *effect = DROPEFFECT_COPY;
        }
        s_dx->drop_target_drive = -1;
        return S_OK;
    }
};

static LRESULT CALLBACK RendererWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // Function keys belong to the guest -- DOS applications lean on them
    // heavily. Route F1-F12 straight to the emulated keyboard without
    // letting ImGui see them (no UI shortcut uses a function key).
    bool is_fkey = (wp >= VK_F1 && wp <= VK_F12) &&
                   (msg == WM_KEYDOWN || msg == WM_KEYUP ||
                    msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP);

    // Ctrl+Alt: toggle mouse capture (in either press order). Swallow
    // the chord so neither ImGui nor the guest reacts to it.
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !(lp & (1 << 30)) &&
        s_mouse &&
        ((wp == VK_MENU && (GetKeyState(VK_CONTROL) & 0x8000)) ||
         (wp == VK_CONTROL && (GetKeyState(VK_MENU) & 0x8000)))) {
        set_mouse_capture(hwnd, !s_mouse_cap);
        return 0;
    }

    // While captured, the host mouse belongs to the guest: swallow all
    // mouse messages before ImGui sees them.
    if (s_mouse_cap && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST)
        return 0;

    // Losing focus (Alt+Tab etc.) always releases the capture.
    if (msg == WM_KILLFOCUS)
        set_mouse_capture(hwnd, false);

    if (!is_fkey && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return true;

    // Alt+Enter: toggle borderless fullscreen. Swallow the key entirely
    // so it neither reaches the emulated keyboard nor beeps.
    if (msg == WM_SYSKEYDOWN && wp == VK_RETURN) {
        if (!(lp & (1 << 30)) && s_dx)   // ignore auto-repeat
            s_dx->toggle_fullscreen();
        return 0;
    }
    if (msg == WM_SYSKEYUP && wp == VK_RETURN)
        return 0;

    // Track client size changes (fullscreen toggle, user resize).
    // The swap chain resize is applied between frames.
    if (msg == WM_SIZE && s_dx && wp != SIZE_MINIMIZED) {
        s_dx->request_resize(LOWORD(lp), HIWORD(lp));
        return 0;
    }

    // Forward keyboard events to the emulated keyboard.
    // Only when ImGui doesn't want keyboard input (not typing in a text
    // field) -- except function keys, which are always the guest's.
    if (s_kbd && ImGui::GetCurrentContext()
        && (is_fkey || !ImGui::GetIO().WantCaptureKeyboard)
        && s_dx && s_dx->scheduler && !s_dx->scheduler->is_paused()) {
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            uint8_t xt = TestKeyboard::vk_to_xt((int)wp);
            if (xt) {
                s_kbd->inject_key(xt);
            }
        } else if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
            uint8_t xt = TestKeyboard::vk_to_xt((int)wp);
            if (xt) {
                s_kbd->inject_key(xt | 0x80);
            }
        }
    }

    // WM_DROPFILES handled by OLE IDropTarget (DropTarget class above).
    if (msg == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void Renderer::render_loop(std::stop_token stop) {
    s_kbd = kbd_;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int monW = GetSystemMetrics(SM_CXSCREEN);
    int monH = GetSystemMetrics(SM_CYSCREEN);
    int winH = monH * 2 / 3;
    int winW = winH * 4 / 3;
    int x = (monW - winW) / 2;
    int y = (monH - winH) / 2;

    RECT wr = { 0, 0, winW, winH };
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = RendererWndProc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.lpszClassName = L"BenchRenderer";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    s_mouse = mouse_;
    const wchar_t* title = ega_ ? L"IBM 5150 - EGA"
                         : cga_ ? L"IBM 5150 - CGA"
                                : L"IBM 5150 - MDA";
    s_base_title = title;
    HWND hwnd = CreateWindowW(L"BenchRenderer", title,
        WS_OVERLAPPEDWINDOW, x, y,
        wr.right - wr.left, wr.bottom - wr.top,
        nullptr, nullptr, wc.hInstance, nullptr);
    // OLE drag-drop for live highlighting during drag
    OleInitialize(nullptr);
    auto* dropTarget = new DropTarget(hwnd);
    RegisterDragDrop(hwnd, dropTarget);
    dropTarget->Release();  // RegisterDragDrop AddRef'd

    DxState dx;
    s_dx = &dx;
    dx.clk_cycles = clk_cycles_;
    dx.scheduler = scheduler_;
    dx.cpu = cpu_;
    dx.mem = mem_;
    dx.dma = dma_;
    dx.pic = pic_;
    dx.pit = pit_;
    dx.bus_probe = bus_probe_;
    dx.dbg_visible = &dbg_visible_;
    dx.drive_a_path = disk_a_path_;
    dx.drive_a_loaded = disk_a_path_;
    dx.fdc = fdc_;
    dx.cga = cga_;
    dx.ega = ega_;
    if (ega_) {
        // The CGA-tuned bezel size/center trims don't apply to the
        // EGA's CRTC-derived painted window.
        dx.bz_hsize = 1.0f;
        dx.bz_vsize = 1.0f;
        dx.bz_hpos = 0.0f;
        dx.bz_vpos = 0.0f;
    }
    dx.clk_gen = clk_gen_;
    dx.sys_info = sys_info_;
    dx.renderer_owner = this;
    // Create rasterizer based on installed display card
    if (ega_)
        dx.rasterizer = std::make_unique<EgaRasterizer>(ega_);
    else if (cga_)
        dx.rasterizer = std::make_unique<CgaRasterizer>(cga_);
    else if (vram_)
        dx.rasterizer = std::make_unique<MdaRasterizer>(mda_card_, vram_);
    if (!dx.init(hwnd, winW, winH, mda_card_)) {
        spdlog::error("[Renderer] Failed to init DX11");
        return;
    }

    ShowWindow(hwnd, SW_SHOW);
    running_.store(true);
    ready_.count_down();

    MSG msg = {};
    while (!stop.stop_requested() && msg.message != WM_QUIT) {
        if (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        } else {
            // Pick up pending board signal binding from main thread.
            if (brd_map_ready_.load(std::memory_order_acquire)) {
                dx.board_view.bind_signals(pending_brd_map_);
                brd_map_ready_.store(false, std::memory_order_release);
            }

            pump_mouse_capture(hwnd);
            dx.apply_resize();
            dx.render_display();
            dx.render_overlay();
            dx.present();
        }
    }

    set_mouse_capture(hwnd, false);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    s_dx = nullptr;
    RevokeDragDrop(hwnd);
    OleUninitialize();
    DestroyWindow(hwnd);
    running_.store(false);
}

void Renderer::set_disk_a_path(const std::string& path) { disk_a_path_ = path; }

std::string Renderer::take_pending_load() {
    if (!load_requested_.load(std::memory_order_acquire)) return {};
    load_requested_.store(false, std::memory_order_release);
    return std::move(load_path_);
}

int Renderer::take_pending_rom_set() {
    if (!rom_change_requested_.load(std::memory_order_acquire)) return -1;
    rom_change_requested_.store(false, std::memory_order_release);
    return rom_set_choice_;
}

void Renderer::start(const uint8_t* vram, const uint64_t* clk_cycles,
                     Scheduler* scheduler, IC_8088* cpu,
                     const MemoryView* mem, IC_8237A* dma,
                     const ISA_MDA* mda_card,
                     const BusProbe* bus,
                     TestKeyboard* kbd,
                     ISA_FloppyController* fdc,
                     const ISA_CGA* cga,
                     IC_8284A* clk_gen,
                     const SystemInfo& sys_info,
                     const IC_8259A* pic,
                     const IC_8253* pit,
                     const ISA_EGA* ega,
                     SerialMouse* mouse) {
    vram_ = vram;
    clk_cycles_ = clk_cycles;
    scheduler_ = scheduler;
    cpu_ = cpu;
    mem_ = mem;
    dma_ = dma;
    pic_ = pic;
    pit_ = pit;
    mda_card_ = mda_card;
    bus_probe_ = bus;
    cga_ = cga;
    ega_ = ega;
    mouse_ = mouse;
    kbd_ = kbd;
    fdc_ = fdc;
    clk_gen_ = clk_gen;
    sys_info_ = sys_info;
    thread_ = std::jthread([this](std::stop_token stop) {
        render_loop(stop);
    });
    ready_.wait();
}

void Renderer::bind_board_signals(const std::unordered_map<std::string, int>& brd_map) {
    pending_brd_map_ = brd_map;
    brd_map_ready_.store(true, std::memory_order_release);
}

void Renderer::stop() {
    if (thread_.joinable()) {
        thread_.request_stop();
        if (running_.load())
            PostThreadMessage(GetThreadId(thread_.native_handle()), WM_QUIT, 0, 0);
        thread_.join();
    }
}

} // namespace bench
