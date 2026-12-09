#include "app.hpp"
#include "ui_theme.hpp"
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>
#include <fstream>
#include <algorithm>
#include <cmath>
#include <stdexcept>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
namespace {
enum AccentState : DWORD {
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_BLURBEHIND = 3,
    ACCENT_ENABLE_ACRYLICBLURBEHIND = 4,
};
struct AccentPolicy {
    DWORD state{};
    DWORD flags{};
    DWORD gradient_color{};
    DWORD animation_id{};
};
struct WindowCompositionAttribData {
    DWORD attrib{};
    PVOID pv_data{};
    SIZE_T cb_data{};
};
using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(HWND, WindowCompositionAttribData*);

void apply_window_backdrop(HWND window, bool acrylic, int preset_idx) {
    // Enable Win11 crisp rounded corners and dark mode framing when supported.
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    constexpr DWORD kDwmwaWindowCornerPreference = 33;
    constexpr DWORD kDwmwcpRound = 2;
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(window, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));
    const DWORD corner = kDwmwcpRound;
    DwmSetWindowAttribute(window, kDwmwaWindowCornerPreference, &corner, sizeof(corner));

    bool wca_applied = false;
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        if (const auto set_wca = reinterpret_cast<SetWindowCompositionAttributeFn>(
                GetProcAddress(user32, "SetWindowCompositionAttribute"))) {
            AccentPolicy policy{};
            if (acrylic) {
                policy.state = ACCENT_ENABLE_ACRYLICBLURBEHIND;
                policy.flags = 2;
                policy.gradient_color = ud::theme::preset_at(preset_idx).acrylic_tint_abgr;
            } else {
                policy.state = ACCENT_DISABLED;
            }
            WindowCompositionAttribData data{19 /* WCA_ACCENT_POLICY */, &policy, sizeof(policy)};
            wca_applied = set_wca(window, &data) != FALSE;
        }
    }
    if (!wca_applied) {
        constexpr DWORD kDwmwaSystemBackdropType = 38;
        const DWORD backdrop = acrylic ? 3u /* DWMSBT_TRANSIENTWINDOW */ : 1u /* DWMSBT_NONE */;
        DwmSetWindowAttribute(window, kDwmwaSystemBackdropType, &backdrop, sizeof(backdrop));
    }
}

ID3D11Device* device{};
ID3D11DeviceContext* context{};
IDXGISwapChain1* swap_chain{};
ID3D11RenderTargetView* render_target{};
IDCompositionDevice* composition{};
IDCompositionTarget* composition_target{};
IDCompositionVisual* composition_visual{};
ud::App* current_app{};
bool close_after_task{};
float dpi_changed{};
UINT resize_width{}, resize_height{};

void release_target() {
    if (context) context->OMSetRenderTargets(0, nullptr, nullptr);
    if (render_target) { render_target->Release(); render_target = nullptr; }
}
void create_target() {
    ID3D11Texture2D* back_buffer{};
    if (FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer)))) throw std::runtime_error("无法创建窗口缓冲区");
    const auto result = device->CreateRenderTargetView(back_buffer, nullptr, &render_target);
    back_buffer->Release();
    if (FAILED(result)) throw std::runtime_error("无法创建窗口渲染目标");
}
void release_graphics() {
    ud::release_ui_assets();
    release_target();
    if (composition_visual) { composition_visual->Release(); composition_visual = nullptr; }
    if (composition_target) { composition_target->Release(); composition_target = nullptr; }
    if (composition) { composition->Release(); composition = nullptr; }
    if (swap_chain) { swap_chain->Release(); swap_chain = nullptr; }
    if (context) { context->Release(); context = nullptr; }
    if (device) { device->Release(); device = nullptr; }
}
void create_graphics(HWND window) {
    D3D_FEATURE_LEVEL level{};
    const D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    auto result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &device, &level, &context);
    if (FAILED(result)) result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &device, &level, &context);
    if (FAILED(result)) throw std::runtime_error("DirectX 11 初始化失败");
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    RECT area{}; GetClientRect(window, &area);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = area.right; desc.Height = area.bottom; desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1; desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateSwapChainForComposition(device, &desc, nullptr, &swap_chain)) ||
        FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition))) ||
        FAILED(composition->CreateTargetForHwnd(window, TRUE, &composition_target)) ||
        FAILED(composition->CreateVisual(&composition_visual)) || FAILED(composition_visual->SetContent(swap_chain)) ||
        FAILED(composition_target->SetRoot(composition_visual)) || FAILED(composition->Commit()))
        throw std::runtime_error("无法创建透明原生窗口");
    create_target();
}
LRESULT WINAPI procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    // Alt+Space belongs to the native window menu, not the focused ImGui button.
    if ((message == WM_SYSKEYDOWN || message == WM_SYSKEYUP) && wparam == VK_SPACE)
        return DefWindowProcW(window, message, wparam, lparam);
    if (ImGui_ImplWin32_WndProcHandler(window, message, wparam, lparam)) return TRUE;
    switch (message) {
    case WM_NCCALCSIZE:
        if (wparam) return 0;
        break;
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}; ScreenToClient(window, &point);
        RECT area{}; GetClientRect(window, &area);
        const auto scale = GetDpiForWindow(window) / 96.f;
        const int edge = static_cast<int>(6 * scale);
        if (!IsZoomed(window)) {
            const bool left = point.x < edge, right = point.x >= area.right - edge;
            const bool top = point.y < edge, bottom = point.y >= area.bottom - edge;
            if (top && left) return HTTOPLEFT; if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT; if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT; if (right) return HTRIGHT; if (top) return HTTOP; if (bottom) return HTBOTTOM;
        }
        const int toolbar_left = static_cast<int>((ud::theme::sidebar_width + ud::theme::header_toolbar_left_offset) * scale);
        const int toolbar_right = static_cast<int>((ud::theme::sidebar_width + ud::theme::header_toolbar_right_offset) * scale);
        if (point.y >= 16 * scale && point.y < 60 * scale && point.x >= toolbar_left && point.x < toolbar_right) return HTCLIENT;
        if (point.y < ud::theme::header_height * scale && point.x < area.right - 138 * scale) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_SIZE:
        if (wparam != SIZE_MINIMIZED) { resize_width = LOWORD(lparam); resize_height = HIWORD(lparam); }
        return 0;
    case WM_DPICHANGED: {
        dpi_changed = HIWORD(wparam) / 96.f;
        const auto* rectangle = reinterpret_cast<RECT*>(lparam);
        SetWindowPos(window, nullptr, rectangle->left, rectangle->top, rectangle->right - rectangle->left, rectangle->bottom - rectangle->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        const float scale = GetDpiForWindow(window) / 96.f;
        MONITORINFO monitor{sizeof(monitor)}; GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
        info->ptMaxPosition = {monitor.rcWork.left - monitor.rcMonitor.left, monitor.rcWork.top - monitor.rcMonitor.top};
        info->ptMaxSize = {monitor.rcWork.right - monitor.rcWork.left, monitor.rcWork.bottom - monitor.rcWork.top};
        info->ptMinTrackSize = {std::min(static_cast<LONG>(ud::theme::min_width * scale), info->ptMaxSize.x), std::min(static_cast<LONG>(ud::theme::min_height * scale), info->ptMaxSize.y)};
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wparam & 0xfff0) == SC_KEYMENU && lparam != VK_SPACE) return 0;
        break;
    case WM_CLOSE:
        if (current_app && current_app->view().busy) { current_app->cancel(); close_after_task = true; return 0; }
        DestroyWindow(window); return 0;
    case WM_DESTROY:
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void print(const std::string& message, bool error = false) {
    const auto handle = GetStdHandle(error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    if (handle && handle != INVALID_HANDLE_VALUE) { DWORD written{}; WriteFile(handle, message.data(), static_cast<DWORD>(message.size()), &written, nullptr); }
}

void save_backbuffer_png(const ud::fs::path& out_path) {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back)))) throw std::runtime_error("Cannot get swapchain buffer");
    D3D11_TEXTURE2D_DESC desc{}; back->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC stage_desc = desc;
    stage_desc.BindFlags = 0; stage_desc.Usage = D3D11_USAGE_STAGING;
    stage_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; stage_desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&stage_desc, nullptr, &staging))) throw std::runtime_error("Cannot create staging texture");
    context->CopyResource(staging.Get(), back.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) throw std::runtime_error("Cannot map staging texture");
    std::vector<uint8_t> bgra(static_cast<size_t>(desc.Width) * desc.Height * 4);
    for (UINT y = 0; y < desc.Height; ++y) {
        const auto* src = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
        auto* dst = bgra.data() + static_cast<size_t>(y) * desc.Width * 4;
        for (UINT x = 0; x < desc.Width; ++x) {
            // Composite premultiplied glass over a realistic soft-blurred wallpaper backdrop so translucency is clear in offline snapshots.
            const float fx = static_cast<float>(x) / std::max(1u, desc.Width);
            const float fy = static_cast<float>(y) / std::max(1u, desc.Height);
            const float d1 = (fx - 0.78f) * (fx - 0.78f) + (fy - 0.22f) * (fy - 0.22f);
            const float d2 = (fx - 0.24f) * (fx - 0.24f) + (fy - 0.76f) * (fy - 0.76f);
            const float d3 = (fx - 0.52f) * (fx - 0.52f) + (fy - 0.48f) * (fy - 0.48f);
            const float orb1 = std::exp(-d1 * 7.5f);   // bright cool silver-white desktop highlight
            const float orb2 = std::exp(-d2 * 6.5f);   // warm crimson-amber wallpaper accent
            const float orb3 = std::exp(-d3 * 12.0f);  // mid-screen diagonal sheen
            const float wave = 0.5f + 0.5f * std::sin((fx * 2.2f + fy * 1.4f) * 3.14159f);
            const float bg_r = 26.f + 125.f * orb1 + 140.f * orb2 + 48.f * orb3 + 22.f * wave;
            const float bg_g = 28.f + 132.f * orb1 + 42.f * orb2 + 52.f * orb3 + 24.f * wave;
            const float bg_b = 34.f + 150.f * orb1 + 56.f * orb2 + 64.f * orb3 + 30.f * wave;
            const float a = src[x * 4 + 3] / 255.f;
            const float inv = 1.f - a;
            dst[x * 4 + 0] = static_cast<uint8_t>(std::clamp(src[x * 4 + 0] + bg_b * inv, 0.f, 255.f));
            dst[x * 4 + 1] = static_cast<uint8_t>(std::clamp(src[x * 4 + 1] + bg_g * inv, 0.f, 255.f));
            dst[x * 4 + 2] = static_cast<uint8_t>(std::clamp(src[x * 4 + 2] + bg_r * inv, 0.f, 255.f));
            dst[x * 4 + 3] = 255;
        }
    }
    context->Unmap(staging.Get(), 0);
    if (!out_path.parent_path().empty()) ud::fs::create_directories(out_path.parent_path());
    ComPtr<IWICImagingFactory> factory; ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder; ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromFilename(out_path.c_str(), GENERIC_WRITE)) ||
        FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) ||
        FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(desc.Width, desc.Height)))
        throw std::runtime_error("Cannot initialize PNG encoder");
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt)) ||
        FAILED(frame->WritePixels(desc.Height, desc.Width * 4, static_cast<UINT>(bgra.size()), bgra.data())) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        throw std::runtime_error("Cannot write UI snapshot PNG");
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    bool headless=false;
    bool com_init = false, class_registered = false, win32_init = false, dx11_init = false;
    HWND window{};
    const wchar_t* class_name = L"UnleashedDumperV2";
    auto cleanup_gui = [&]() {
        current_app = nullptr;
        if (dx11_init) { ImGui_ImplDX11_Shutdown(); dx11_init = false; }
        if (win32_init) { ImGui_ImplWin32_Shutdown(); win32_init = false; }
        if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
        if (window && IsWindow(window)) { DestroyWindow(window); window = nullptr; }
        release_graphics();
        if (class_registered) { UnregisterClassW(class_name, instance); class_registered = false; }
        if (com_init) { CoUninitialize(); com_init = false; }
    };
    try {
        int count{};
        auto argv = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!argv) return 2;
        struct ArgvGuard { LPWSTR* ptr; ~ArgvGuard() { if (ptr) LocalFree(ptr); } } argv_guard{argv};
        for(int i=1;i<count;++i) {
            const std::wstring arg=argv[i];
            if(arg==L"--scan"||arg==L"--dma"||arg==L"--dump-pe"||arg==L"--latest"||arg==L"--help"||arg==L"--snapshot") headless=true;
        }
        ud::fs::path scan_path, open_path, output, snapshot_path;
        std::string region, version;
        int glass_preset_override = -1;
        int workspace_override = -1;
        int window_w_override = 0, window_h_override = 0;
        bool dma = false, dump_pe = false, help = false, latest = false;
        for (int i = 1; i < count; ++i) {
            const std::wstring arg = argv[i];
            if (arg == L"--scan" && i + 1 < count) scan_path = argv[++i];
            else if (arg == L"--open" && i + 1 < count) open_path = argv[++i];
            else if (arg == L"--out" && i + 1 < count) output = argv[++i];
            else if (arg == L"--snapshot" && i + 1 < count) snapshot_path = argv[++i];
            else if (arg == L"--glass-preset" && i + 1 < count) glass_preset_override = std::stoi(ud::utf8(argv[++i]));
            else if (arg == L"--workspace" && i + 1 < count) {
                const auto ws = ud::utf8(argv[++i]);
                if (ws == "offsets") workspace_override = 0;
                else if (ws == "assets") workspace_override = 1;
                else throw std::runtime_error("无效的工作台名称，请使用 offsets 或 assets");
            }
            else if (arg == L"--window-size" && i + 1 < count) {
                const auto sz = ud::utf8(argv[++i]);
                const auto x_pos = sz.find_first_of("xX");
                if (x_pos == std::string::npos) throw std::runtime_error("窗口尺寸格式应为 宽x高（例如 960x640）");
                window_w_override = std::stoi(sz.substr(0, x_pos));
                window_h_override = std::stoi(sz.substr(x_pos + 1));
            }
            else if (arg == L"--region" && i + 1 < count) region = ud::utf8(argv[++i]);
            else if (arg == L"--version" && i + 1 < count) version = ud::utf8(argv[++i]);
            else if (arg == L"--dma") dma = true;
            else if (arg == L"--dump-pe") dump_pe = true;
            else if (arg == L"--latest") latest = true;
            else if (arg == L"--help") help = true;
            else { throw std::runtime_error("参数无效。使用 --scan <PE或采集目录> --out <导出位置>，--dump-pe --out <目录>，或 --open <文件> 打开界面"); }
        }
        if (help) { print("UnleashedDumperV2 --scan <PE|capture> --region CN|WORLD|NEXON --out <directory> [--version <name>]\nUnleashedDumperV2 --open <PE|report.json|result.json> [--region CN|WORLD|NEXON] [--version <name>] [--out <directory>]\nUnleashedDumperV2 --latest\nUnleashedDumperV2 --dma --region CN|WORLD|NEXON --out <directory> [--version <name>]\nUnleashedDumperV2 --dump-pe --out <directory> [--region CN|WORLD|NEXON] [--version <name>]\n"); return 0; }
        if (!region.empty() && region != "CN" && region != "WORLD" && region != "NEXON") throw std::runtime_error("请选择 CN、WORLD 或 NEXON");
        if (region.empty() && !version.empty()) throw std::runtime_error("手填版本需要同时选择 --region CN、WORLD 或 NEXON");
        if (unsigned(!scan_path.empty()) + unsigned(!open_path.empty()) + unsigned(dma) + unsigned(dump_pe) + unsigned(latest) > 1)
            throw std::runtime_error("请选择一种输入：文件分析、打开界面、DMA、PE 导出或版本查询");
        if (latest) {
            const auto candidates = ud::latest_versions();
            for (const auto& line : candidates) {
                for (const auto& v : line.variants) print(line.region + "\t" + v.version + "\t" + v.services + "\n");
                if (!line.error.empty()) print(line.region + "\t" + line.error + "\n", true);
            }
            return std::all_of(candidates.begin(), candidates.end(), [](const ud::VersionLine& line) { return line.error.empty() && !line.variants.empty(); }) ? 0 : 3;
        }
        const auto runtime = ud::executable_dir();
        if (dump_pe) {
            if (!snapshot_path.empty())
                throw std::runtime_error("--dump-pe 不能与 --snapshot 混用");
            if (output.empty()) throw std::runtime_error("PE 镜像导出需要 --out 指定输出目录");
            ud::DmaSession session(runtime);
            auto image = session.capture({}, {});
            ud::fs::create_directories(output);
            ud::fs::path dest_dir = output;
            std::string folder_ver;
            if (!region.empty()) {
                const std::string raw_ver = !version.empty() ? version : image.version;
                folder_ver = ud::archive_version_folder(region, raw_ver);
                dest_dir = ud::allocate_pe_dump_dir(output, region, folder_ver);
            }
            const auto summary = ud::save_pe_dump(image, dest_dir, {}, region, folder_ver);
            const auto cmf = ud::extract_cmf_crypto(image);
            ud::fs::path cmf_path;
            if (cmf.valid) {
                const uint32_t build_hint = ud::parse_build_number(!folder_ver.empty() ? folder_ver : (!version.empty() ? version : image.version));
                cmf_path = ud::save_cmf_override(cmf, summary.pe_path.parent_path(), build_hint);
            }
            print(ud::utf8(summary.pe_path.wstring()) + "\n");
            print(ud::utf8(summary.coverage_path.wstring()) + "\n");
            if (!cmf_path.empty()) print(ud::utf8(cmf_path.wstring()) + "\n");
            return summary.code_complete ? 0 : 3;
        }
        if (!scan_path.empty() || dma) {
            if (region.empty()) throw std::runtime_error("使用 --region CN、WORLD 或 NEXON 选择本次线路");
            if (output.empty()) throw std::runtime_error("命令行扫描需要 --out 指定导出位置");
            ud::Result result;
            if (dma) { ud::DmaSession session(runtime); result = ud::scan(session.capture({}, {}), runtime / "rules.json", runtime, region); }
            else result = ud::scan(ud::Image::load(scan_path), runtime / "rules.json", runtime, region);
            result.archive_version = version;
            result.archive_version = ud::result_version(result);
            ud::fs::create_directories(output);
            const auto directory = ud::save_bundle(result, output);
            print(ud::utf8(directory.wstring()) + "\n");
            return result.located_count() ? 0 : 3;
        }
        com_init = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
        ImGui_ImplWin32_EnableDpiAwareness();
        WNDCLASSEXW klass{sizeof(WNDCLASSEXW), CS_CLASSDC, procedure, 0, 0, instance, nullptr, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, class_name, nullptr};
        if (!RegisterClassExW(&klass)) throw std::runtime_error("无法建立原生窗口");
        class_registered = true;
        const float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0,0}, MONITOR_DEFAULTTOPRIMARY));
        MONITORINFO monitor{sizeof(monitor)}; GetMonitorInfoW(MonitorFromPoint(POINT{0,0}, MONITOR_DEFAULTTOPRIMARY), &monitor);
        const int desired_w = window_w_override >= ud::theme::min_width ? window_w_override : 1280;
        const int desired_h = window_h_override >= ud::theme::min_height ? window_h_override : 820;
        const int width = std::min(static_cast<int>(desired_w * scale), static_cast<int>(monitor.rcWork.right - monitor.rcWork.left - 32));
        const int height = std::min(static_cast<int>(desired_h * scale), static_cast<int>(monitor.rcWork.bottom - monitor.rcWork.top - 32));
        window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, klass.lpszClassName, L"Unleashed Dumper", WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
            monitor.rcWork.left + (monitor.rcWork.right - monitor.rcWork.left - width) / 2, monitor.rcWork.top + (monitor.rcWork.bottom - monitor.rcWork.top - height) / 2,
            width, height, nullptr, nullptr, instance, nullptr);
        if (!window) throw std::runtime_error("无法建立程序窗口");
        create_graphics(window);
        ud::load_ui_assets(device,runtime);
        IMGUI_CHECKVERSION(); ImGui::CreateContext();
        ud::initialize_theme(scale);
        win32_init = ImGui_ImplWin32_Init(window);
        if (!win32_init) throw std::runtime_error("无法初始化 Win32 界面后端");
        dx11_init = ImGui_ImplDX11_Init(device, context);
        if (!dx11_init) throw std::runtime_error("无法初始化 DirectX 11 界面后端");
        int exit_code = 0;
        {
            ud::App app(runtime); current_app = &app;
            if (glass_preset_override >= 0) {
                app.set_glass_acrylic(true, false);
                app.set_glass_preset(glass_preset_override, false);
            }
            if (workspace_override >= 0) {
                app.set_workspace(workspace_override);
            }
            bool last_acrylic = app.view().glass_acrylic;
            int last_preset = app.view().glass_preset;
            apply_window_backdrop(window, last_acrylic, last_preset);
            if (!region.empty()) app.select_line(region == "CN" ? 0 : region == "WORLD" ? 1 : 2);
            app.set_version(version);
            if (!output.empty()) app.set_output(output);
            if (!open_path.empty()) app.open(open_path, true);
            ShowWindow(window, SW_SHOWNORMAL); UpdateWindow(window);
            BringWindowToTop(window);
            if(!SetForegroundWindow(window)) {
                FLASHWINFO attention{sizeof(attention),window,FLASHW_TRAY,3,0}; FlashWindowEx(&attention);
            }
            bool finished = false;
            int snapshot_frames = 0;
            while (!finished) {
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&message); DispatchMessageW(&message);
                    if (message.message == WM_QUIT) finished = true;
                }
                if (finished) break;
                const auto cur_view = app.view();
                if (cur_view.glass_acrylic != last_acrylic || cur_view.glass_preset != last_preset) {
                    last_acrylic = cur_view.glass_acrylic;
                    last_preset = cur_view.glass_preset;
                    apply_window_backdrop(window, last_acrylic, last_preset);
                }
                if (close_after_task && !app.view().busy) { PostMessageW(window, WM_CLOSE, 0, 0); continue; }
                if (IsIconic(window)) { Sleep(20); continue; }
                if (resize_width && resize_height) {
                    release_target();
                    if (FAILED(swap_chain->ResizeBuffers(0, resize_width, resize_height, DXGI_FORMAT_UNKNOWN, 0))) throw std::runtime_error("窗口缓冲区无法调整大小");
                    resize_width = resize_height = 0; create_target();
                }
                if (dpi_changed) { ImGui_ImplDX11_InvalidateDeviceObjects(); ud::initialize_theme(dpi_changed); dpi_changed = 0; }
                ImGui_ImplDX11_NewFrame(); ImGui_ImplWin32_NewFrame(); ImGui::NewFrame();
                ud::draw_ui(app, window);
                ImGui::Render();
                const float clear[]{0,0,0,0};
                context->OMSetRenderTargets(1, &render_target, nullptr); context->ClearRenderTargetView(render_target, clear);
                ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
                if (!snapshot_path.empty()) {
                    const auto snap_state = app.view();
                    if (!snap_state.busy && ++snapshot_frames >= 8) {
                        if (snap_state.error) {
                            print(snap_state.message + "\n", true);
                            exit_code = 3;
                        } else {
                            save_backbuffer_png(snapshot_path);
                        }
                        finished = true;
                    }
                }
                const auto status = swap_chain->Present(1, 0);
                if (status == DXGI_STATUS_OCCLUDED) Sleep(20);
                else if (FAILED(status)) throw std::runtime_error("DirectX 显示设备不可用，请重新打开程序");
            }
            current_app = nullptr;
        }
        cleanup_gui();
        return exit_code;
    } catch (const std::exception& error) {
        cleanup_gui();
        print(std::string(error.what()) + "\n", true);
        if (!headless)
            MessageBoxW(nullptr, ud::wide(error.what()).c_str(), L"Unleashed Dumper v2.5", MB_OK | MB_ICONERROR);
        return 2;
    }
}
