#include "p3fes/platform/d3d11_presenter.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <string>

namespace p3fes::platform {
namespace {

using Microsoft::WRL::ComPtr;

// A full-screen triangle from SV_VertexID; the picture is sampled bilinearly.
constexpr const char* kShader = R"(
Texture2D frame : register(t0);
SamplerState smp : register(s0);
struct VsOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VsOut vs(uint id : SV_VertexID) {
    VsOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 ps(VsOut i) : SV_Target { return float4(frame.Sample(smp, i.uv).rgb, 1); }
)";

constexpr const wchar_t* kClassName = L"P3FESNativeFrame";

class D3d11Window final : public render::FramePresenter {
public:
    ~D3d11Window() override
    {
        if (hwnd_) DestroyWindow(hwnd_);
    }

    bool init(const std::string& title, int width, int height, std::string* error)
    {
        auto fail = [&](const char* what) {
            if (error) *error = what;
            return false;
        };
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &D3d11Window::proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc); // fails harmlessly when already registered

        RECT r{0, 0, width, height};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        std::wstring wtitle(title.begin(), title.end());
        hwnd_ = CreateWindowExW(0, kClassName, wtitle.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, this);
        if (!hwnd_) return fail("CreateWindowEx failed");
        ShowWindow(hwnd_, SW_SHOW);

        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 2;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd_;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                                 D3D11_SDK_VERSION, &sd, &swap_, &device_, nullptr, &ctx_)))
            return fail("D3D11CreateDeviceAndSwapChain failed");

        ComPtr<ID3DBlob> vsb, psb, err;
        if (FAILED(D3DCompile(kShader, std::strlen(kShader), "present", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, &err)) ||
            FAILED(D3DCompile(kShader, std::strlen(kShader), "present", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, &err)))
            return fail("shader compilation failed");
        if (FAILED(device_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_)) ||
            FAILED(device_->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_)))
            return fail("shader creation failed");
        D3D11_SAMPLER_DESC smp{};
        smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        smp.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device_->CreateSamplerState(&smp, &sampler_))) return fail("sampler creation failed");
        return createTarget() || fail("render target creation failed");
    }

    bool present(std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba) override
    {
        pump();
        if (closed_ || width == 0 || height == 0 || rgba.size() < std::size_t{width} * height * 4u) return !closed_;
        if (resized_) {
            rtv_.Reset();
            ctx_->OMSetRenderTargets(0, nullptr, nullptr);
            swap_->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
            createTarget();
            resized_ = false;
        }
        if (width != texW_ || height != texH_) {
            tex_.Reset();
            srv_.Reset();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = width;
            td.Height = height;
            td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DYNAMIC;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device_->CreateTexture2D(&td, nullptr, &tex_)) ||
                FAILED(device_->CreateShaderResourceView(tex_.Get(), nullptr, &srv_)))
                return true;
            texW_ = width;
            texH_ = height;
        }
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx_->Map(tex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            for (std::uint32_t y = 0; y < height; ++y)
                std::memcpy(static_cast<std::uint8_t*>(m.pData) + std::size_t{y} * m.RowPitch,
                            rgba.data() + std::size_t{y} * width * 4u, std::size_t{width} * 4u);
            ctx_->Unmap(tex_.Get(), 0);
        }
        // Keep a 4:3 picture (the PS2 output aspect), letterboxed in the client area.
        RECT c{};
        GetClientRect(hwnd_, &c);
        const float cw = static_cast<float>(std::max<LONG>(1, c.right - c.left));
        const float ch = static_cast<float>(std::max<LONG>(1, c.bottom - c.top));
        float vw = cw, vh = cw * 3.0f / 4.0f;
        if (vh > ch) {
            vh = ch;
            vw = ch * 4.0f / 3.0f;
        }
        const float black[4] = {0, 0, 0, 1};
        ctx_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
        ctx_->ClearRenderTargetView(rtv_.Get(), black);
        D3D11_VIEWPORT vp{(cw - vw) / 2, (ch - vh) / 2, vw, vh, 0, 1};
        ctx_->RSSetViewports(1, &vp);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx_->VSSetShader(vs_.Get(), nullptr, 0);
        ctx_->PSSetShader(ps_.Get(), nullptr, 0);
        ctx_->PSSetShaderResources(0, 1, srv_.GetAddressOf());
        ctx_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
        ctx_->Draw(3, 0);
        swap_->Present(0, 0); // no vsync: the emulation is not paced by the display
        ++frames_;
        return true;
    }

    [[nodiscard]] std::uint64_t framesPresented() const override { return frames_; }

private:
    static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        auto* self = reinterpret_cast<D3d11Window*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self) {
            switch (msg) {
            case WM_CLOSE: self->closed_ = true; return 0;
            case WM_SIZE: self->resized_ = true; break;
            case WM_DESTROY: self->hwnd_ = nullptr; break;
            default: break;
            }
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    void pump()
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    bool createTarget()
    {
        ComPtr<ID3D11Texture2D> back;
        if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
        return SUCCEEDED(device_->CreateRenderTargetView(back.Get(), nullptr, &rtv_));
    }

    HWND hwnd_ = nullptr;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IDXGISwapChain> swap_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11Texture2D> tex_;
    ComPtr<ID3D11ShaderResourceView> srv_;
    std::uint32_t texW_ = 0, texH_ = 0;
    bool closed_ = false, resized_ = false;
    std::uint64_t frames_ = 0;
};

} // namespace

std::unique_ptr<render::FramePresenter> openD3d11Window(const std::string& title, int width, int height, std::string* error)
{
    auto w = std::make_unique<D3d11Window>();
    if (!w->init(title, width, height, error)) return nullptr;
    return w;
}

} // namespace p3fes::platform
