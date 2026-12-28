#include "versus/ui/preview_surface.h"

#include <QResizeEvent>
#include <QShowEvent>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <spdlog/spdlog.h>

#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
#endif

namespace versus::ui {

namespace {
int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

struct PreviewSurface::Impl {
    std::mutex mutex;
    std::condition_variable wake;
    std::shared_ptr<const video::CapturedFrame> pending; // newest frame not yet drawn
    bool redraw = false;                                 // size changed or picture cleared
    bool cleared = true;
    bool stop = false;
    bool visible = false;
    int width = 0, height = 0;                           // device pixels
    std::atomic<int64_t> lastSubmitMs{0};
    std::atomic<double> presentedFps{0.0};
    std::atomic<double> renderMs{0.0};
    std::thread thread;

#ifdef _WIN32
    HWND hwnd = nullptr;

    // Render-thread state.
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11VertexShader> vertexShader;
    ComPtr<ID3D11PixelShader> pixelShader;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> textureView;
    int textureWidth = 0, textureHeight = 0;
    int targetWidth = 0, targetHeight = 0;
    bool havePicture = false;

    bool createDevice() {
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = E_FAIL;
        for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
            hr = D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, &context);
            if (SUCCEEDED(hr)) break;
        }
        if (FAILED(hr)) {
            spdlog::warn("[Preview] No Direct3D device for the preview (0x{:08x})", static_cast<unsigned>(hr));
            return false;
        }
        static const char *source =
            "Texture2D picture : register(t0); SamplerState smooth : register(s0);"
            "struct V { float4 position : SV_Position; float2 uv : TEXCOORD0; };"
            "V vs(uint id : SV_VertexID) { V v; v.uv = float2((id << 1) & 2, id & 2);"
            "  v.position = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1); return v; }"
            "float4 ps(V v) : SV_Target { return float4(picture.Sample(smooth, v.uv).rgb, 1); }";
        ComPtr<ID3DBlob> vs, ps, errors;
        if (FAILED(D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vs, &errors)) ||
            FAILED(D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0, &ps, &errors)) ||
            FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertexShader)) ||
            FAILED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixelShader))) {
            spdlog::warn("[Preview] Could not build the preview shaders");
            return false;
        }
        D3D11_SAMPLER_DESC samplerDesc{};
        samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; // with mipmaps: clean when shrunk a lot
        samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
        return SUCCEEDED(device->CreateSamplerState(&samplerDesc, &sampler));
    }

    bool ensureSwapChain(int w, int h) {
        if (w <= 0 || h <= 0) return false;
        if (swapChain && w == targetWidth && h == targetHeight) return true;
        target.Reset();
        if (context) context->OMSetRenderTargets(0, nullptr, nullptr);
        if (!swapChain) {
            ComPtr<IDXGIDevice> dxgiDevice;
            ComPtr<IDXGIAdapter> adapter;
            ComPtr<IDXGIFactory2> factory;
            if (FAILED(device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
                FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = static_cast<UINT>(w);
            desc.Height = static_cast<UINT>(h);
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            desc.Scaling = DXGI_SCALING_STRETCH;
            desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            HRESULT hr = factory->CreateSwapChainForHwnd(device.Get(), hwnd, &desc, nullptr, nullptr, &swapChain);
            if (FAILED(hr)) {
                // Older systems: fall back to the non-flip model.
                desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
                desc.BufferCount = 1;
                hr = factory->CreateSwapChainForHwnd(device.Get(), hwnd, &desc, nullptr, nullptr, &swapChain);
            }
            if (FAILED(hr)) {
                spdlog::warn("[Preview] Could not create the preview swap chain (0x{:08x})", static_cast<unsigned>(hr));
                return false;
            }
            factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        } else if (FAILED(swapChain->ResizeBuffers(0, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_UNKNOWN, 0))) {
            return false;
        }
        ComPtr<ID3D11Texture2D> backBuffer;
        if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) ||
            FAILED(device->CreateRenderTargetView(backBuffer.Get(), nullptr, &target))) return false;
        targetWidth = w;
        targetHeight = h;
        return true;
    }

    bool upload(const video::CapturedFrame &frame) {
        if (frame.format != video::CapturedFrame::Format::BGRA || frame.width <= 0 || frame.height <= 0) return false;
        const int stride = frame.stride > 0 ? frame.stride : frame.width * 4;
        if (stride < frame.width * 4 ||
            frame.data.size() < static_cast<size_t>(stride) * static_cast<size_t>(frame.height)) return false;
        if (!texture || frame.width != textureWidth || frame.height != textureHeight) {
            texture.Reset();
            textureView.Reset();
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = static_cast<UINT>(frame.width);
            desc.Height = static_cast<UINT>(frame.height);
            desc.MipLevels = 0; // full chain, generated on the GPU after each upload
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture)) ||
                FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &textureView))) {
                texture.Reset();
                return false;
            }
            textureWidth = frame.width;
            textureHeight = frame.height;
        }
        context->UpdateSubresource(texture.Get(), 0, nullptr, frame.data.data(), static_cast<UINT>(stride), 0);
        context->GenerateMips(textureView.Get());
        return true;
    }

    // Returns false when the device was lost and everything must be rebuilt.
    bool draw() {
        const float background[4] = {0x05 / 255.0f, 0x09 / 255.0f, 0x0d / 255.0f, 1.0f};
        context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
        context->ClearRenderTargetView(target.Get(), background);
        if (havePicture && textureView && textureWidth > 0 && textureHeight > 0) {
            // Fit the picture inside the surface, keeping its shape.
            const double scale = std::min(static_cast<double>(targetWidth) / textureWidth,
                                          static_cast<double>(targetHeight) / textureHeight);
            D3D11_VIEWPORT viewport{};
            viewport.Width = static_cast<float>(textureWidth * scale);
            viewport.Height = static_cast<float>(textureHeight * scale);
            viewport.TopLeftX = (targetWidth - viewport.Width) / 2.0f;
            viewport.TopLeftY = (targetHeight - viewport.Height) / 2.0f;
            viewport.MaxDepth = 1.0f;
            context->RSSetViewports(1, &viewport);
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context->IASetInputLayout(nullptr);
            context->VSSetShader(vertexShader.Get(), nullptr, 0);
            context->PSSetShader(pixelShader.Get(), nullptr, 0);
            context->PSSetShaderResources(0, 1, textureView.GetAddressOf());
            context->PSSetSamplers(0, 1, sampler.GetAddressOf());
            context->Draw(3, 0);
            ID3D11ShaderResourceView *none = nullptr;
            context->PSSetShaderResources(0, 1, &none);
        }
        const HRESULT hr = swapChain->Present(1, 0); // in step with the display
        return hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET;
    }

    void releaseDevice() {
        target.Reset();
        swapChain.Reset();
        textureView.Reset();
        texture.Reset();
        sampler.Reset();
        pixelShader.Reset();
        vertexShader.Reset();
        if (context) context->ClearState();
        context.Reset();
        device.Reset();
        textureWidth = textureHeight = targetWidth = targetHeight = 0;
    }

    void run() {
        int presented = 0;
        double spentMs = 0.0;
        int64_t windowStart = steadyMs();
        int64_t retryAfter = 0;
        for (;;) {
            std::shared_ptr<const video::CapturedFrame> frame;
            bool wantRedraw = false, wasCleared = false;
            int w = 0, h = 0;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait_for(lock, std::chrono::milliseconds(250),
                              [this] { return stop || (visible && (pending || redraw)); });
                if (stop) break;
                if (!visible) {
                    pending.reset(); // nothing is shown: do no work at all
                    continue;
                }
                frame = std::move(pending);
                pending.reset();
                wantRedraw = redraw;
                redraw = false;
                wasCleared = cleared;
                w = width;
                h = height;
            }
            const int64_t now = steadyMs();
            if (now - windowStart >= 1000) {
                presentedFps.store(presented * 1000.0 / static_cast<double>(now - windowStart));
                renderMs.store(presented > 0 ? spentMs / presented : 0.0);
                presented = 0;
                spentMs = 0.0;
                windowStart = now;
            }
            if (!frame && !wantRedraw) continue;
            if (!device) {
                if (now < retryAfter) continue;
                if (!createDevice()) {
                    releaseDevice();
                    retryAfter = now + 5000;
                    continue;
                }
            }
            if (!ensureSwapChain(w, h)) continue;
            const auto started = std::chrono::steady_clock::now();
            if (wasCleared && !frame) havePicture = false;
            if (frame && upload(*frame)) havePicture = true;
            const auto worked = std::chrono::steady_clock::now();
            if (!draw()) {
                releaseDevice();
                retryAfter = steadyMs() + 1000;
                continue;
            }
            if (frame) {
                ++presented;
                // Time spent working, not the wait for the display inside Present.
                spentMs += std::chrono::duration<double, std::milli>(worked - started).count();
            }
        }
        releaseDevice();
    }
#else
    void run() {}
#endif
};

PreviewSurface::PreviewSurface(QWidget *parent) : QWidget(parent), impl_(std::make_unique<Impl>()) {
#ifdef _WIN32
    // A window of its own that Qt does not paint into; Direct3D owns its pixels.
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    setAttribute(Qt::WA_PaintOnScreen);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_OpaquePaintEvent);
#endif
    setAccessibleName("Live source preview");
}

PreviewSurface::~PreviewSurface() {
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stop = true;
    }
    impl_->wake.notify_all();
    if (impl_->thread.joinable()) impl_->thread.join();
}

QPaintEngine *PreviewSurface::paintEngine() const {
#ifdef _WIN32
    return nullptr;
#else
    return QWidget::paintEngine();
#endif
}

void PreviewSurface::submit(std::shared_ptr<const video::CapturedFrame> frame) {
    if (!frame || frame->format != video::CapturedFrame::Format::BGRA) return;
    impl_->lastSubmitMs.store(steadyMs(), std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->pending = std::move(frame);
        impl_->cleared = false;
    }
    impl_->wake.notify_one();
}

void PreviewSurface::clear() {
    impl_->lastSubmitMs.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->pending.reset();
        impl_->cleared = true;
        impl_->redraw = true;
    }
    impl_->wake.notify_one();
}

bool PreviewSurface::hasRecentPicture() const {
    const int64_t last = impl_->lastSubmitMs.load(std::memory_order_relaxed);
    return last > 0 && steadyMs() - last < 1000;
}

double PreviewSurface::presentedFps() const { return hasRecentPicture() ? impl_->presentedFps.load() : 0.0; }

double PreviewSurface::renderMsPerFrame() const { return impl_->renderMs.load(); }

void PreviewSurface::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
#ifdef _WIN32
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->hwnd = reinterpret_cast<HWND>(winId());
        impl_->width = static_cast<int>(width() * devicePixelRatioF());
        impl_->height = static_cast<int>(height() * devicePixelRatioF());
        impl_->visible = true;
        impl_->redraw = true;
    }
    if (!impl_->thread.joinable()) impl_->thread = std::thread([this] { impl_->run(); });
    impl_->wake.notify_one();
#endif
}

void PreviewSurface::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->visible = false;
}

void PreviewSurface::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->width = static_cast<int>(width() * devicePixelRatioF());
        impl_->height = static_cast<int>(height() * devicePixelRatioF());
        impl_->redraw = true;
    }
    impl_->wake.notify_one();
}

void PreviewSurface::paintEvent(QPaintEvent *) {
    // Direct3D draws this window. Ask for the current picture again when the
    // system says the window needs repainting (uncovered, restored).
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->redraw = true;
    }
    impl_->wake.notify_one();
}

}  // namespace versus::ui
