#include "app.hpp"
#include "resource.h"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <cwchar>
#include <filesystem>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

ID3D11Device* g_pd3dDevice = nullptr;
ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
IDXGISwapChain* g_pSwapChain = nullptr;
bool g_SwapChainOccluded = false;
UINT g_ResizeWidth = 0;
UINT g_ResizeHeight = 0;
ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;

void CreateRenderTarget() {
    ID3D11Texture2D* pBackBuffer = nullptr;
    if (SUCCEEDED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer))) && pBackBuffer != nullptr) {
        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
        pBackBuffer->Release();
    }
}

void CleanupRenderTarget() {
    if (g_mainRenderTargetView) {
        g_mainRenderTargetView->Release();
        g_mainRenderTargetView = nullptr;
    }
}

bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 0;
    sd.BufferDesc.RefreshRate.Denominator = 0;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    UINT createDeviceFlags = 0;
    D3D_FEATURE_LEVEL featureLevel{};
    const D3D_FEATURE_LEVEL featureLevelArray[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT res = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createDeviceFlags,
        featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
        &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext
    );
    if (FAILED(res)) {
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        res = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createDeviceFlags,
            featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
            &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext
        );
    }
    if (res == DXGI_ERROR_UNSUPPORTED) {
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        res = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, createDeviceFlags,
            featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
            &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext
        );
    }
    if (FAILED(res)) {
        return false;
    }

    CreateRenderTarget();
    return true;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

static vortex64::Vortex64App* g_app_ptr = nullptr;

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) {
        return true;
    }

    switch (msg) {
        case vortex64::WM_VORTEX64_TRAY:
            if (g_app_ptr != nullptr) {
                g_app_ptr->handle_tray_message(lParam);
            }
            return 0;
        case WM_COMMAND:
            if (g_app_ptr != nullptr) {
                switch (LOWORD(wParam)) {
                    case vortex64::ID_TRAY_SHOW:
                        ShowWindow(hWnd, SW_RESTORE);
                        SetForegroundWindow(hWnd);
                        return 0;
                    case vortex64::ID_TRAY_OSD:
                        g_app_ptr->toggle_osd_from_tray();
                        return 0;
                    case vortex64::ID_TRAY_EXIT:
                        DestroyWindow(hWnd);
                        return 0;
                    default:
                        break;
                }
            }
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) return 0;
            g_ResizeWidth = LOWORD(lParam);
            g_ResizeHeight = HIWORD(lParam);
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0) == SC_KEYMENU) return 0;
            if ((wParam & 0xFFF0) == SC_MINIMIZE && g_app_ptr != nullptr &&
                g_app_ptr->settings().minimize_to_tray && g_app_ptr->tray_attached()) {
                ShowWindow(hWnd, SW_HIDE);
                return 0;
            }
            break;
        case WM_CLOSE:
            if (g_app_ptr != nullptr && g_app_ptr->settings().close_to_tray && g_app_ptr->tray_attached()) {
                ShowWindow(hWnd, SW_HIDE);
                return 0;
            }
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

void ApplyVortex64Theme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.FrameRounding = 4.0f;
    style.ChildRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.FramePadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 5.0f);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg]        = ImVec4(0.08f, 0.09f, 0.11f, 1.00f);
    colors[ImGuiCol_ChildBg]         = ImVec4(0.10f, 0.11f, 0.14f, 1.00f);
    colors[ImGuiCol_Header]          = ImVec4(0.18f, 0.34f, 0.54f, 0.70f);
    colors[ImGuiCol_HeaderHovered]   = ImVec4(0.22f, 0.43f, 0.68f, 0.85f);
    colors[ImGuiCol_HeaderActive]    = ImVec4(0.25f, 0.49f, 0.78f, 1.00f);
    colors[ImGuiCol_Button]          = ImVec4(0.18f, 0.34f, 0.54f, 0.85f);
    colors[ImGuiCol_ButtonHovered]   = ImVec4(0.24f, 0.45f, 0.70f, 1.00f);
    colors[ImGuiCol_ButtonActive]    = ImVec4(0.15f, 0.29f, 0.47f, 1.00f);
    colors[ImGuiCol_TableHeaderBg]   = ImVec4(0.14f, 0.17f, 0.22f, 1.00f);
    colors[ImGuiCol_TableRowBg]      = ImVec4(0.10f, 0.11f, 0.14f, 1.00f);
    colors[ImGuiCol_TableRowBgAlt]   = ImVec4(0.12f, 0.13f, 0.17f, 1.00f);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR lpCmdLine, int nShowCmd) {
    bool smoke_test = (lpCmdLine != nullptr && std::wcsstr(lpCmdLine, L"--smoke-test") != nullptr);
    bool force_load_driver = (lpCmdLine != nullptr && std::wcsstr(lpCmdLine, L"--load-driver") != nullptr);

    if (!smoke_test) {
        auto pre_settings = vortex64::SettingsManager::load();
        if ((pre_settings.auto_load_driver || force_load_driver) &&
            !vortex64::DriverInterface::is_process_elevated() &&
            !force_load_driver) {
            wchar_t exe_path[MAX_PATH]{};
            DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
            if (len > 0 && len < MAX_PATH) {
                std::wstring dir = std::filesystem::path(exe_path).parent_path().wstring();
                HINSTANCE res = ShellExecuteW(
                    nullptr, L"runas", exe_path, L"--load-driver", dir.c_str(), SW_SHOWNORMAL);
                if (reinterpret_cast<INT_PTR>(res) > 32) {
                    return 0;
                }
            }
        }
    }

    ImGui_ImplWin32_EnableDpiAwareness();

    HICON app_icon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_VORTEX64_ICON));
    HICON app_icon_sm = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_VORTEX64_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    HBRUSH dark_bg = CreateSolidBrush(RGB(20, 23, 28));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = app_icon ? app_icon : LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = app_icon_sm ? app_icon_sm : wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = dark_bg;
    wc.lpszClassName = L"Vortex64WindowClass";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"Vortex64 Extreme - System Diagnostics & Monitoring",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 820,
        nullptr, nullptr, wc.hInstance, nullptr
    );
    if (!hwnd) {
        DeleteObject(dark_bg);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    BOOL use_dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &use_dark, sizeof(use_dark));

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        DeleteObject(dark_bg);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    // Pre-clear swapchain before showing window so there is zero white startup flash
    {
        const float init_col[4] = {0.08f, 0.09f, 0.11f, 1.00f};
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, init_col);
        g_pSwapChain->Present(0, 0);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    ApplyVortex64Theme();

    const std::filesystem::path segoe_reg  = "C:\\Windows\\Fonts\\segoeui.ttf";
    const std::filesystem::path segoe_semi = "C:\\Windows\\Fonts\\seguisb.ttf";
    const std::filesystem::path segoe_bold = "C:\\Windows\\Fonts\\segoeuib.ttf";
    const std::filesystem::path bold_or_reg =
        std::filesystem::exists(segoe_semi) ? segoe_semi :
        (std::filesystem::exists(segoe_bold) ? segoe_bold : segoe_reg);

    if (std::filesystem::exists(segoe_reg)) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 2;
        cfg.RasterizerMultiply = 1.05f;
        // Index 0: Regular body (17px)
        io.Fonts->AddFontFromFileTTF(segoe_reg.string().c_str(), 17.0f, &cfg, io.Fonts->GetGlyphRangesCyrillic());
        // Index 1: Section / Page Title SemiBold (22px)
        io.Fonts->AddFontFromFileTTF(bold_or_reg.string().c_str(), 22.0f, &cfg, io.Fonts->GetGlyphRangesCyrillic());
        // Index 2: Big KPI Metric SemiBold (26px)
        io.Fonts->AddFontFromFileTTF(bold_or_reg.string().c_str(), 26.0f, &cfg, io.Fonts->GetGlyphRangesCyrillic());
        // Index 3: Small Secondary Caption (14.5px)
        io.Fonts->AddFontFromFileTTF(segoe_reg.string().c_str(), 14.5f, &cfg, io.Fonts->GetGlyphRangesCyrillic());
    }

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    vortex64::Vortex64App app;
    g_app_ptr = &app;
    app.initialize(hwnd, hInstance, force_load_driver, smoke_test);

    if (!smoke_test) {
        if (app.settings().startup_window_mode == vortex64::StartupWindowMode::MinimizeTaskbar) {
            ShowWindow(hwnd, SW_MINIMIZE);
        } else if (app.settings().startup_window_mode == vortex64::StartupWindowMode::MinimizeTray) {
            ShowWindow(hwnd, SW_HIDE);
        } else {
            ShowWindow(hwnd, nShowCmd ? nShowCmd : SW_SHOWDEFAULT);
            UpdateWindow(hwnd);
        }
    }

    bool done = false;
    int frames_rendered = 0;
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) {
                done = true;
            }
        }
        if (done || app.consume_exit_request()) break;

        if (!smoke_test && g_SwapChainOccluded && g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            Sleep(10);
            continue;
        }
        g_SwapChainOccluded = false;

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        app.render_frame();

        ImGui::Render();
        const auto cc = app.clear_color();
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, cc.data());
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        HRESULT hr = g_pSwapChain->Present(1, 0);
        g_SwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);

        ++frames_rendered;
        if (smoke_test && frames_rendered >= 2) {
            done = true;
        }
    }

    app.shutdown();
    g_app_ptr = nullptr;

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    DeleteObject(dark_bg);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
