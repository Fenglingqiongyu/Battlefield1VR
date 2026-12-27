#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <cwchar>
#include <shellapi.h>

using Microsoft::WRL::ComPtr;

namespace {

LRESULT CALLBACK SmokeWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void PumpMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

DWORD ParseHoldMsFromCommandLine() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        return 0;
    }
    DWORD holdMs = 0;
    for (int i = 1; i + 1 < argc; ++i) {
        if (_wcsicmp(argv[i], L"--hold-ms") == 0) {
            long val = wcstol(argv[i + 1], nullptr, 10);
            if (val > 0 && val <= 60000) {
                holdMs = static_cast<DWORD>(val);
            }
        }
    }
    LocalFree(argv);
    return holdMs;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    DWORD holdMs = ParseHoldMsFromCommandLine();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = SmokeWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"BF1VR_SmokeTestWnd";
    if (!RegisterClassExW(&wc)) {
        return 1;
    }

    HWND hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"BF1VR Phase 1.5 Smoke Test",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT, 640, 480,
        nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) {
        return 2;
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 640;
    sd.BufferDesc.Height = 480;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    ComPtr<IDXGISwapChain> swapChain;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL fl{};

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION,
        &sd, &swapChain, &device, &fl, &context);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION,
            &sd, &swapChain, &device, &fl, &context);
    }
    if (FAILED(hr) || !swapChain || !device || !context) {
        DestroyWindow(hwnd);
        return 3;
    }

    auto createRTV = [&]() -> ComPtr<ID3D11RenderTargetView> {
        ComPtr<ID3D11Texture2D> bb;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (SUCCEEDED(swapChain->GetBuffer(0, IID_PPV_ARGS(&bb)))) {
            device->CreateRenderTargetView(bb.Get(), nullptr, &rtv);
        }
        return rtv;
    };

    ComPtr<ID3D11RenderTargetView> rtv = createRTV();
    const float clearColor[4] = { 0.1f, 0.2f, 0.4f, 1.0f };

    ULONGLONG startTick = GetTickCount64();
    int frame = 0;
    while (frame < 30 || (holdMs > 0 && (GetTickCount64() - startTick) < holdMs)) {
        PumpMessages();
        if (rtv) {
            context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
            context->ClearRenderTargetView(rtv.Get(), clearColor);
        }
        swapChain->Present(1, 0);
        Sleep(16);
        ++frame;
    }

    // Release RTV before ResizeBuffers
    context->OMSetRenderTargets(0, nullptr, nullptr);
    rtv.Reset();

    hr = swapChain->ResizeBuffers(0, 800, 600, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        DestroyWindow(hwnd);
        return 4;
    }

    rtv = createRTV();
    for (int i = 0; i < 10; ++i) {
        PumpMessages();
        if (rtv) {
            context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
            context->ClearRenderTargetView(rtv.Get(), clearColor);
        }
        swapChain->Present(1, 0);
        Sleep(16);
    }

    context->OMSetRenderTargets(0, nullptr, nullptr);
    rtv.Reset();
    swapChain.Reset();
    context.Reset();
    device.Reset();
    DestroyWindow(hwnd);
    return 0;
}
