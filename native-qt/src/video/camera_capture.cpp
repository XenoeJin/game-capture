#include "versus/video/camera_capture.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <limits>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

#include <spdlog/spdlog.h>

#ifdef _WIN32
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <wrl/implements.h>
// Fork: DirectShow, for cameras that Media Foundation does not list (OBS Virtual Camera).
#include <dshow.h>
#pragma comment(lib, "strmiids.lib")
#endif

namespace versus::video {

#ifdef _WIN32

namespace {

using Microsoft::WRL::ComPtr;

std::string hresultText(HRESULT hr) {
    std::ostringstream stream;
    stream << "0x" << std::hex << std::uppercase << static_cast<uint32_t>(hr);
    return stream.str();
}

bool isLikelyCameraBusyError(HRESULT hr) {
    return hr == MF_E_HW_MFT_FAILED_START_STREAMING ||
           hr == MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED ||
           hr == MF_E_VIDEO_DEVICE_LOCKED ||
           hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) ||
           hr == HRESULT_FROM_WIN32(ERROR_BUSY);
}

std::string cameraReadError(HRESULT hr, bool starting) {
    const std::string code = hresultText(hr);
    if (isLikelyCameraBusyError(hr)) {
        return (starting
                    ? "Could not start the selected camera"
                    : "Camera capture stopped") +
            std::string(" (") + code +
            "). The camera may already be in use by another app. Close the other app or choose a different camera, then try again.";
    }
    return (starting
                ? "Could not get a first frame from the selected camera"
                : "Camera frame capture failed") +
        std::string(" (") + code +
        "). Check that the camera is connected, allowed in Windows privacy settings, and not in use by another app.";
}

std::string wideToUtf8(const wchar_t *value) {
    if (!value || !*value) {
        return {};
    }
    const int required = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    if (required <= 1) {
        return {};
    }
    std::string result(static_cast<size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value, -1, result.data(), required, nullptr, nullptr);
    result.resize(static_cast<size_t>(required - 1));
    return result;
}

std::wstring utf8ToWide(const std::string &value) {
    if (value.empty()) {
        return {};
    }
    const int required = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (required <= 0) {
        return {};
    }
    std::wstring result(static_cast<size_t>(required), L'\0');
    MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), required);
    return result;
}

class ScopedComApartment {
  public:
    ScopedComApartment() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initialized_ = SUCCEEDED(hr);
        usable_ = initialized_ || hr == RPC_E_CHANGED_MODE;
        result_ = hr;
    }

    ~ScopedComApartment() {
        if (initialized_) {
            CoUninitialize();
        }
    }

    bool usable() const { return usable_; }
    HRESULT result() const { return result_; }

  private:
    bool initialized_ = false;
    bool usable_ = false;
    HRESULT result_ = E_FAIL;
};

class ScopedMediaFoundation {
  public:
    ScopedMediaFoundation() {
        result_ = MFStartup(MF_VERSION, MFSTARTUP_FULL);
        started_ = SUCCEEDED(result_);
    }

    ~ScopedMediaFoundation() {
        if (started_) {
            MFShutdown();
        }
    }

    bool started() const { return started_; }
    HRESULT result() const { return result_; }

  private:
    bool started_ = false;
    HRESULT result_ = E_FAIL;
};

struct NativeMediaTypeChoice {
    ComPtr<IMFMediaType> type;
    GUID subtype = GUID_NULL;
    UINT32 width = 0;
    UINT32 height = 0;
    UINT32 fpsNumerator = 0;
    UINT32 fpsDenominator = 1;
    int64_t score = std::numeric_limits<int64_t>::max();
};

struct SourceReaderSampleEvent {
    HRESULT status = E_FAIL;
    DWORD streamIndex = 0;
    DWORD flags = 0;
    LONGLONG timestamp = 0;
    ComPtr<IMFSample> sample;
};

enum class SourceReaderWaitResult {
    Sample,
    Timeout,
    Cancelled
};

class SourceReaderCallback final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          IMFSourceReaderCallback> {
  public:
    STDMETHODIMP OnReadSample(HRESULT status,
                              DWORD streamIndex,
                              DWORD flags,
                              LONGLONG timestamp,
                              IMFSample *sample) override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (cancelled_) {
                return S_OK;
            }
            SourceReaderSampleEvent event;
            event.status = status;
            event.streamIndex = streamIndex;
            event.flags = flags;
            event.timestamp = timestamp;
            event.sample = sample;
            events_.push_back(std::move(event));
        }
        condition_.notify_all();
        return S_OK;
    }

    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent *) override {
        return S_OK;
    }

    STDMETHODIMP OnFlush(DWORD) override {
        condition_.notify_all();
        return S_OK;
    }

    SourceReaderWaitResult waitForSample(SourceReaderSampleEvent &event,
                                         std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!condition_.wait_for(lock, timeout, [this]() {
                return cancelled_ || !events_.empty();
            })) {
            return SourceReaderWaitResult::Timeout;
        }
        if (cancelled_) {
            return SourceReaderWaitResult::Cancelled;
        }
        event = std::move(events_.front());
        events_.pop_front();
        return SourceReaderWaitResult::Sample;
    }

    void cancel() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cancelled_ = true;
            events_.clear();
        }
        condition_.notify_all();
    }

  private:
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<SourceReaderSampleEvent> events_;
    bool cancelled_ = false;
};

int subtypePenalty(const GUID &subtype) {
    if (IsEqualGUID(subtype, MFVideoFormat_RGB32) ||
        IsEqualGUID(subtype, MFVideoFormat_ARGB32)) {
        return 0;
    }
    if (IsEqualGUID(subtype, MFVideoFormat_NV12)) {
        return 10;
    }
    if (IsEqualGUID(subtype, MFVideoFormat_YUY2) ||
        IsEqualGUID(subtype, MFVideoFormat_UYVY)) {
        return 20;
    }
    if (IsEqualGUID(subtype, MFVideoFormat_MJPG)) {
        return 30;
    }
    if (IsEqualGUID(subtype, MFVideoFormat_I420) ||
        IsEqualGUID(subtype, MFVideoFormat_IYUV) ||
        IsEqualGUID(subtype, MFVideoFormat_YV12)) {
        return 40;
    }
    return 100;
}

int64_t mediaTypeScore(UINT32 width,
                       UINT32 height,
                       UINT32 fpsNumerator,
                       UINT32 fpsDenominator,
                       int requestedWidth,
                       int requestedHeight,
                       int requestedFps,
                       const GUID &subtype) {
    const int safeWidth = std::max(1, requestedWidth);
    const int safeHeight = std::max(1, requestedHeight);
    const double actualFps = fpsDenominator > 0
        ? static_cast<double>(fpsNumerator) / static_cast<double>(fpsDenominator)
        : 0.0;
    const double targetFps = static_cast<double>(std::max(1, requestedFps));

    const int64_t widthDelta = std::llabs(static_cast<int64_t>(width) - safeWidth);
    const int64_t heightDelta = std::llabs(static_cast<int64_t>(height) - safeHeight);
    const double requestedAspect = static_cast<double>(safeWidth) / static_cast<double>(safeHeight);
    const double actualAspect = height > 0
        ? static_cast<double>(width) / static_cast<double>(height)
        : requestedAspect;
    const int64_t aspectPenalty = static_cast<int64_t>(
        std::llround(std::abs(actualAspect - requestedAspect) * 2000.0));
    const int64_t fpsPenalty = static_cast<int64_t>(
        std::llround(std::abs(actualFps - targetFps) * 40.0));
    const int64_t belowTargetFpsPenalty = actualFps + 0.5 < targetFps
        ? static_cast<int64_t>(std::llround((targetFps - actualFps) * 20.0))
        : 0;

    return (widthDelta * 3) +
           (heightDelta * 3) +
           aspectPenalty +
           fpsPenalty +
           belowTargetFpsPenalty +
           subtypePenalty(subtype);
}

std::vector<NativeMediaTypeChoice> enumerateNativeTypes(IMFSourceReader *reader,
                                                         int requestedWidth,
                                                         int requestedHeight,
                                                         int requestedFps) {
    std::vector<NativeMediaTypeChoice> choices;
    if (!reader) {
        return choices;
    }

    for (DWORD index = 0;; ++index) {
        ComPtr<IMFMediaType> type;
        const HRESULT hr = reader->GetNativeMediaType(
            MF_SOURCE_READER_FIRST_VIDEO_STREAM, index, type.GetAddressOf());
        if (hr == MF_E_NO_MORE_TYPES) {
            break;
        }
        if (FAILED(hr) || !type) {
            continue;
        }

        GUID majorType = GUID_NULL;
        GUID subtype = GUID_NULL;
        UINT32 width = 0;
        UINT32 height = 0;
        UINT32 fpsNumerator = 0;
        UINT32 fpsDenominator = 1;
        if (FAILED(type->GetGUID(MF_MT_MAJOR_TYPE, &majorType)) ||
            !IsEqualGUID(majorType, MFMediaType_Video) ||
            FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
            FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height)) ||
            width == 0 ||
            height == 0) {
            continue;
        }
        if (FAILED(MFGetAttributeRatio(
                type.Get(), MF_MT_FRAME_RATE, &fpsNumerator, &fpsDenominator)) ||
            fpsNumerator == 0 ||
            fpsDenominator == 0) {
            fpsNumerator = 30;
            fpsDenominator = 1;
        }

        NativeMediaTypeChoice choice;
        choice.type = type;
        choice.subtype = subtype;
        choice.width = width;
        choice.height = height;
        choice.fpsNumerator = fpsNumerator;
        choice.fpsDenominator = fpsDenominator;
        choice.score = mediaTypeScore(
            width,
            height,
            fpsNumerator,
            fpsDenominator,
            requestedWidth,
            requestedHeight,
            requestedFps,
            subtype);
        choices.push_back(std::move(choice));
    }

    std::stable_sort(choices.begin(), choices.end(), [](const auto &left, const auto &right) {
        return left.score < right.score;
    });
    return choices;
}

HRESULT configureBgraOutput(IMFSourceReader *reader,
                            const NativeMediaTypeChoice &choice,
                            ComPtr<IMFMediaType> &actualOutputType) {
    if (!reader || !choice.type) {
        return E_INVALIDARG;
    }

    HRESULT hr = reader->SetCurrentMediaType(
        MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, choice.type.Get());
    if (FAILED(hr)) {
        return hr;
    }

    ComPtr<IMFMediaType> outputType;
    hr = MFCreateMediaType(outputType.GetAddressOf());
    if (FAILED(hr)) {
        return hr;
    }
    if (FAILED(hr = outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(hr = outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) ||
        FAILED(hr = MFSetAttributeSize(
            outputType.Get(), MF_MT_FRAME_SIZE, choice.width, choice.height)) ||
        FAILED(hr = MFSetAttributeRatio(
            outputType.Get(),
            MF_MT_FRAME_RATE,
            choice.fpsNumerator,
            choice.fpsDenominator)) ||
        FAILED(hr = MFSetAttributeRatio(
            outputType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) ||
        FAILED(hr = outputType->SetUINT32(
            MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) ||
        FAILED(hr = outputType->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE)) ||
        FAILED(hr = outputType->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE)) ||
        FAILED(hr = outputType->SetUINT32(
            MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(choice.width * 4)))) {
        return hr;
    }

    hr = reader->SetCurrentMediaType(
        MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, outputType.Get());
    if (FAILED(hr)) {
        return hr;
    }

    actualOutputType.Reset();
    return reader->GetCurrentMediaType(
        MF_SOURCE_READER_FIRST_VIDEO_STREAM, actualOutputType.GetAddressOf());
}

int64_t steadyTimestamp100ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
               .count() /
           100;
}

// ---- Fork: DirectShow-only cameras ----------------------------------------
// Media Foundation enumerates kernel-streaming and MF virtual cameras only.
// Software DirectShow sources such as OBS Virtual Camera are missing from it,
// so they are listed and captured through DirectShow instead.

constexpr char kDirectShowIdPrefix[] = "dshow:";

// qedit.h is no longer part of the Windows SDK; these are its definitions.
const CLSID kClsidSampleGrabber = {0xC1F400A0, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
const CLSID kClsidNullRenderer = {0xC1F400A4, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};

MIDL_INTERFACE("0579154A-2B53-4994-B0D0-E773148EFF85")
ISampleGrabberCB : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SampleCB(double sampleTime, IMediaSample *sample) = 0;
    virtual HRESULT STDMETHODCALLTYPE BufferCB(double sampleTime, BYTE *buffer, long length) = 0;
};

MIDL_INTERFACE("6B652FFF-11FE-4fce-92AD-0266B5D7C78F")
ISampleGrabber : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL oneShot) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE *type) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE *type) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL buffer) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long *size, long *buffer) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample **sample) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB *callback, long whichMethod) = 0;
};

void freeMediaTypeContents(AM_MEDIA_TYPE &type) {
    if (type.cbFormat) CoTaskMemFree(type.pbFormat);
    if (type.pUnk) type.pUnk->Release();
    type.cbFormat = 0;
    type.pbFormat = nullptr;
    type.pUnk = nullptr;
}

struct DirectShowCamera {
    std::string name;
    std::string displayName; // moniker display name, used to open it again
};

// Software video inputs only: entries with a device path are hardware (or MF
// virtual) cameras that Media Foundation already lists.
std::vector<DirectShowCamera> enumerateDirectShowOnlyCameras() {
    std::vector<DirectShowCamera> cameras;
    ComPtr<ICreateDevEnum> deviceEnum;
    HRESULT hr = CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&deviceEnum));
    if (FAILED(hr)) {
        spdlog::warn("[CameraCapture] DirectShow device enumerator unavailable ({})", hresultText(hr));
        return cameras;
    }
    ComPtr<IEnumMoniker> monikers;
    hr = deviceEnum->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &monikers, 0);
    if (hr != S_OK || !monikers) {
        spdlog::debug("[CameraCapture] No DirectShow video inputs ({})", hresultText(hr));
        return cameras;
    }
    for (;;) {
        ComPtr<IMoniker> moniker;
        if (monikers->Next(1, &moniker, nullptr) != S_OK) break;
        ComPtr<IPropertyBag> bag;
        if (FAILED(moniker->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag)))) continue;
        VARIANT path;
        VariantInit(&path);
        const bool hasDevicePath = SUCCEEDED(bag->Read(L"DevicePath", &path, nullptr)) &&
                                   path.vt == VT_BSTR && path.bstrVal && *path.bstrVal;
        VariantClear(&path);
        VARIANT name;
        VariantInit(&name);
        std::string friendly;
        if (SUCCEEDED(bag->Read(L"FriendlyName", &name, nullptr)) && name.vt == VT_BSTR)
            friendly = wideToUtf8(name.bstrVal);
        VariantClear(&name);
        spdlog::debug("[CameraCapture] DirectShow video input '{}' devicePath={}", friendly, hasDevicePath);
        if (hasDevicePath) continue;
        LPOLESTR display = nullptr;
        ComPtr<IBindCtx> bindContext;
        HRESULT displayHr = CreateBindCtx(0, &bindContext);
        if (SUCCEEDED(displayHr)) displayHr = moniker->GetDisplayName(bindContext.Get(), nullptr, &display);
        if (FAILED(displayHr) || !display) {
            spdlog::warn("[CameraCapture] DirectShow video input '{}' has no usable name ({})",
                         friendly, hresultText(displayHr));
            continue;
        }
        DirectShowCamera camera;
        camera.name = friendly.empty() ? std::string("Camera") : friendly;
        camera.displayName = wideToUtf8(display);
        CoTaskMemFree(display);
        if (!camera.displayName.empty()) cameras.push_back(std::move(camera));
    }
    return cameras;
}

// Receives frames on DirectShow's streaming thread and hands the newest one to
// the capture thread.
class DirectShowFrameSink final : public ISampleGrabberCB {
  public:
    DirectShowFrameSink(int width, int height, bool bottomUp, bool nv12)
        : width_(width), height_(height), bottomUp_(bottomUp), nv12_(nv12) {}

    STDMETHODIMP QueryInterface(REFIID riid, void **object) override {
        if (!object) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(ISampleGrabberCB)) {
            *object = static_cast<ISampleGrabberCB *>(this);
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    // Lives on the capture thread's stack for the whole run of the graph.
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP SampleCB(double, IMediaSample *) override { return S_OK; }

    STDMETHODIMP BufferCB(double, BYTE *buffer, long length) override {
        callbacks_.fetch_add(1, std::memory_order_relaxed);
        lastLength_.store(length, std::memory_order_relaxed);
        const size_t stride = static_cast<size_t>(width_) * 4;
        const size_t needed = stride * static_cast<size_t>(height_);
        if (nv12_) return deliverNv12(buffer, length);
        if (!buffer || length < 0 || static_cast<size_t>(length) < needed) return S_OK;
        CapturedFrame frame;
        frame.width = width_;
        frame.height = height_;
        frame.stride = static_cast<int>(stride);
        frame.timestamp = steadyTimestamp100ns();
        frame.format = CapturedFrame::Format::BGRA;
        frame.data.resize(needed);
        for (int y = 0; y < height_; ++y) {
            const int sourceRow = bottomUp_ ? height_ - 1 - y : y;
            std::memcpy(frame.data.data() + static_cast<size_t>(y) * stride,
                        buffer + static_cast<size_t>(sourceRow) * stride, stride);
        }
        // RGB32 leaves the fourth byte undefined; the pipeline treats it as alpha.
        for (size_t i = 3; i < needed; i += 4) frame.data[i] = 0xFF;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            latest_ = std::move(frame);
            hasFrame_ = true;
        }
        ready_.notify_one();
        return S_OK;
    }

    bool wait(CapturedFrame &frame, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!ready_.wait_for(lock, timeout, [this] { return hasFrame_; })) return false;
        frame = std::move(latest_);
        hasFrame_ = false;
        return true;
    }

    // NV12 (what OBS Virtual Camera sends) to BGRA, BT.709 limited range.
    HRESULT deliverNv12(const BYTE *buffer, long length) {
        const size_t w = static_cast<size_t>(width_), h = static_cast<size_t>(height_);
        if (!buffer || length < 0 || static_cast<size_t>(length) < w * h * 3 / 2) return S_OK;
        // Diagnostic: how many delivered frames carry a new picture.
        {
            uint64_t checksum = 1469598103934665603ULL;
            for (size_t i = 0; i < w * h; i += 997) checksum = (checksum ^ buffer[i]) * 1099511628211ULL;
            ++diagFrames_;
            if (checksum != diagLast_) ++diagUnique_;
            diagLast_ = checksum;
            const auto now = std::chrono::steady_clock::now();
            if (now - diagSince_ >= std::chrono::seconds(5)) {
                spdlog::debug("[CameraCapture] DirectShow delivered {} frames in 5 s, {} with a new picture",
                             diagFrames_, diagUnique_);
                diagFrames_ = diagUnique_ = 0;
                diagSince_ = now;
            }
        }
        CapturedFrame frame;
        frame.width = width_;
        frame.height = height_;
        frame.stride = width_ * 4;
        frame.timestamp = steadyTimestamp100ns();
        frame.format = CapturedFrame::Format::BGRA;
        frame.data.resize(w * h * 4);
        const BYTE *yPlane = buffer;
        const BYTE *uvPlane = buffer + w * h;
        auto clip = [](int value) { return static_cast<uint8_t>(value < 0 ? 0 : value > 255 ? 255 : value); };
        for (size_t y = 0; y < h; ++y) {
            const BYTE *yRow = yPlane + y * w;
            const BYTE *uvRow = uvPlane + (y / 2) * w;
            uint8_t *out = frame.data.data() + y * w * 4;
            for (size_t x = 0; x < w; ++x) {
                const int c = 298 * (static_cast<int>(yRow[x]) - 16) + 128;
                const int d = static_cast<int>(uvRow[x & ~static_cast<size_t>(1)]) - 128;
                const int e = static_cast<int>(uvRow[x | 1]) - 128;
                out[0] = clip((c + 541 * d) >> 8);
                out[1] = clip((c - 55 * d - 136 * e) >> 8);
                out[2] = clip((c + 459 * e) >> 8);
                out[3] = 0xFF;
                out += 4;
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            latest_ = std::move(frame);
            hasFrame_ = true;
        }
        ready_.notify_one();
        return S_OK;
    }

    long callbacks() const { return callbacks_.load(std::memory_order_relaxed); }
    long lastLength() const { return lastLength_.load(std::memory_order_relaxed); }

  private:
    std::atomic<long> callbacks_{0};
    std::atomic<long> lastLength_{0};
    const int width_;
    const int height_;
    const bool bottomUp_;
    const bool nv12_;
    uint64_t diagLast_ = 0;
    int diagFrames_ = 0;
    int diagUnique_ = 0;
    std::chrono::steady_clock::time_point diagSince_ = std::chrono::steady_clock::now();
    std::mutex mutex_;
    std::condition_variable ready_;
    CapturedFrame latest_;
    bool hasFrame_ = false;
};

// The sizes and frame rates a DirectShow-only camera offers.
std::vector<CameraMode> enumerateDirectShowModes(const std::string &displayNameUtf8) {
    std::vector<CameraMode> modes;
    const std::wstring displayName = utf8ToWide(displayNameUtf8);
    ComPtr<IBindCtx> bindContext;
    ComPtr<IMoniker> moniker;
    ComPtr<IBaseFilter> source;
    ULONG eaten = 0;
    HRESULT hr = CreateBindCtx(0, &bindContext);
    if (SUCCEEDED(hr)) hr = MkParseDisplayName(bindContext.Get(), displayName.c_str(), &eaten, &moniker);
    if (SUCCEEDED(hr)) hr = moniker->BindToObject(bindContext.Get(), nullptr, IID_PPV_ARGS(&source));
    ComPtr<IGraphBuilder> graph;
    ComPtr<ICaptureGraphBuilder2> builder;
    if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph));
    if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&builder));
    if (SUCCEEDED(hr)) hr = builder->SetFiltergraph(graph.Get());
    if (SUCCEEDED(hr)) hr = graph->AddFilter(source.Get(), L"Camera");
    ComPtr<IAMStreamConfig> config;
    if (SUCCEEDED(hr)) {
        hr = builder->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, source.Get(), IID_PPV_ARGS(&config));
        if (FAILED(hr)) hr = builder->FindInterface(nullptr, &MEDIATYPE_Video, source.Get(), IID_PPV_ARGS(&config));
    }
    if (FAILED(hr) || !config) return modes;
    int count = 0, size = 0;
    if (FAILED(config->GetNumberOfCapabilities(&count, &size)) || size <= 0) return modes;
    std::vector<BYTE> caps(static_cast<size_t>(size));
    for (int index = 0; index < count; ++index) {
        AM_MEDIA_TYPE *type = nullptr;
        if (FAILED(config->GetStreamCaps(index, &type, caps.data())) || !type) continue;
        if (type->formattype == FORMAT_VideoInfo && type->pbFormat && type->cbFormat >= sizeof(VIDEOINFOHEADER)) {
            const auto *header = reinterpret_cast<const VIDEOINFOHEADER *>(type->pbFormat);
            CameraMode mode;
            mode.width = header->bmiHeader.biWidth;
            mode.height = std::abs(header->bmiHeader.biHeight);
            mode.fps = header->AvgTimePerFrame > 0 ? 10000000.0 / static_cast<double>(header->AvgTimePerFrame) : 0.0;
            if (mode.width > 0 && mode.height > 0 && mode.fps > 0) modes.push_back(mode);
        }
        freeMediaTypeContents(*type);
        CoTaskMemFree(type);
    }
    return modes;
}

// Best effort: ask the source for the requested size when it offers exactly that.
void selectDirectShowFormat(ICaptureGraphBuilder2 *builder, IBaseFilter *source, int width, int height) {
    ComPtr<IAMStreamConfig> config;
    if (FAILED(builder->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, source, IID_PPV_ARGS(&config))) || !config)
        return;
    int count = 0, size = 0;
    if (FAILED(config->GetNumberOfCapabilities(&count, &size)) || size <= 0) return;
    std::vector<BYTE> caps(static_cast<size_t>(size));
    for (int index = 0; index < count; ++index) {
        AM_MEDIA_TYPE *type = nullptr;
        if (FAILED(config->GetStreamCaps(index, &type, caps.data())) || !type) continue;
        bool chosen = false;
        if (type->formattype == FORMAT_VideoInfo && type->pbFormat && type->cbFormat >= sizeof(VIDEOINFOHEADER)) {
            const auto *header = reinterpret_cast<const VIDEOINFOHEADER *>(type->pbFormat);
            if (header->bmiHeader.biWidth == width && std::abs(header->bmiHeader.biHeight) == height)
                chosen = SUCCEEDED(config->SetFormat(type));
        }
        freeMediaTypeContents(*type);
        CoTaskMemFree(type);
        if (chosen) return;
    }
}

}  // namespace

class CameraCapture::Impl {
  public:
    ~Impl() {
        stopCapture();
    }

    std::vector<WindowInfo> enumerateCameras() {
        std::vector<WindowInfo> cameras;
        ScopedComApartment apartment;
        if (!apartment.usable()) {
            setLastError("COM initialization failed (" + hresultText(apartment.result()) + ")");
            return cameras;
        }
        ScopedMediaFoundation mediaFoundation;
        if (!mediaFoundation.started()) {
            setLastError("Media Foundation startup failed (" +
                         hresultText(mediaFoundation.result()) + ")");
            return cameras;
        }

        ComPtr<IMFAttributes> attributes;
        HRESULT hr = MFCreateAttributes(attributes.GetAddressOf(), 1);
        if (SUCCEEDED(hr)) {
            hr = attributes->SetGUID(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        }
        if (FAILED(hr)) {
            setLastError("Camera enumeration setup failed (" + hresultText(hr) + ")");
            return cameras;
        }

        IMFActivate **devices = nullptr;
        UINT32 deviceCount = 0;
        hr = MFEnumDeviceSources(attributes.Get(), &devices, &deviceCount);
        if (FAILED(hr)) {
            setLastError("Camera enumeration failed (" + hresultText(hr) + ")");
            return cameras;
        }

        cameras.reserve(deviceCount);
        for (UINT32 index = 0; index < deviceCount; ++index) {
            IMFActivate *device = devices[index];
            if (!device) {
                continue;
            }

            wchar_t *friendlyName = nullptr;
            wchar_t *symbolicLink = nullptr;
            UINT32 friendlyNameLength = 0;
            UINT32 symbolicLinkLength = 0;
            const HRESULT nameHr = device->GetAllocatedString(
                MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME,
                &friendlyName,
                &friendlyNameLength);
            const HRESULT linkHr = device->GetAllocatedString(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,
                &symbolicLink,
                &symbolicLinkLength);

            if (SUCCEEDED(nameHr) && SUCCEEDED(linkHr) && symbolicLink && *symbolicLink) {
                WindowInfo info;
                info.id = wideToUtf8(symbolicLink);
                info.name = wideToUtf8(friendlyName);
                if (info.name.empty()) {
                    info.name = "Camera";
                }
                info.executableName = "Video input device";
                cameras.push_back(std::move(info));
            }

            CoTaskMemFree(friendlyName);
            CoTaskMemFree(symbolicLink);
        }

        for (UINT32 index = 0; index < deviceCount; ++index) {
            if (devices[index]) {
                devices[index]->Release();
            }
        }
        CoTaskMemFree(devices);

        // Fork: add DirectShow-only sources (OBS Virtual Camera) that the list above lacks.
        for (auto &camera : enumerateDirectShowOnlyCameras()) {
            const bool listed = std::any_of(cameras.begin(), cameras.end(),
                [&camera](const WindowInfo &existing) { return existing.name == camera.name; });
            if (listed) continue;
            WindowInfo info;
            info.id = std::string(kDirectShowIdPrefix) + camera.displayName;
            info.name = std::move(camera.name);
            info.executableName = "Video input device (DirectShow)";
            cameras.push_back(std::move(info));
        }

        std::stable_sort(cameras.begin(), cameras.end(), [](const auto &left, const auto &right) {
            return left.name < right.name;
        });
        setLastError({});
        return cameras;
    }

    // Fork: read the sizes and frame rates the camera offers. Opens the camera
    // briefly; returns nothing if it cannot be read.
    std::vector<CameraMode> enumerateModes(const std::string &deviceId) {
        std::vector<CameraMode> modes;
        if (deviceId.empty()) return modes;
        ScopedComApartment apartment;
        if (!apartment.usable()) return modes;
        if (deviceId.rfind(kDirectShowIdPrefix, 0) == 0)
            return enumerateDirectShowModes(deviceId.substr(sizeof(kDirectShowIdPrefix) - 1));
        ScopedMediaFoundation mediaFoundation;
        if (!mediaFoundation.started()) return modes;
        const std::wstring deviceIdWide = utf8ToWide(deviceId);
        ComPtr<IMFAttributes> sourceAttributes;
        HRESULT hr = MFCreateAttributes(sourceAttributes.GetAddressOf(), 2);
        if (SUCCEEDED(hr)) hr = sourceAttributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                                                         MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        if (SUCCEEDED(hr)) hr = sourceAttributes->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,
                                                           deviceIdWide.c_str());
        ComPtr<IMFMediaSource> source;
        if (SUCCEEDED(hr)) hr = MFCreateDeviceSource(sourceAttributes.Get(), source.GetAddressOf());
        ComPtr<IMFSourceReader> reader;
        if (SUCCEEDED(hr) && source)
            hr = MFCreateSourceReaderFromMediaSource(source.Get(), nullptr, reader.GetAddressOf());
        if (SUCCEEDED(hr) && reader) {
            for (DWORD index = 0;; ++index) {
                ComPtr<IMFMediaType> type;
                if (FAILED(reader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                                                      index, type.GetAddressOf())) || !type)
                    break;
                UINT32 width = 0, height = 0, numerator = 0, denominator = 0;
                MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height);
                MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &numerator, &denominator);
                if (width && height && numerator && denominator) {
                    CameraMode mode;
                    mode.width = static_cast<int>(width);
                    mode.height = static_cast<int>(height);
                    mode.fps = static_cast<double>(numerator) / static_cast<double>(denominator);
                    modes.push_back(mode);
                }
            }
        }
        reader.Reset();
        if (source) source->Shutdown();
        return modes;
    }

    bool startCapture(const std::string &deviceId,
                      int requestedWidth,
                      int requestedHeight,
                      int requestedFps,
                      FrameCallback callback) {
        stopCapture();
        cancelStart_.store(false, std::memory_order_release);
        if (deviceId.empty()) {
            setLastError("No camera was selected");
            return false;
        }

        std::promise<bool> initializedPromise;
        auto initializedFuture = initializedPromise.get_future();
        captureThread_ = std::thread(
            [this,
             deviceId,
             requestedWidth,
             requestedHeight,
             requestedFps,
             callback = std::move(callback),
             initializedPromise = std::move(initializedPromise)]() mutable {
                captureLoop(
                    deviceId,
                    requestedWidth,
                    requestedHeight,
                    requestedFps,
                    std::move(callback),
                    std::move(initializedPromise));
            });

        constexpr auto kInitializationTimeout = std::chrono::seconds(10);
        if (initializedFuture.wait_for(kInitializationTimeout) != std::future_status::ready) {
            setLastError(
                "Camera startup did not complete within 10 seconds. The source may be inactive, disconnected, or blocked by its driver. Start the camera source or choose a different camera, then try again.");
            stopCapture();
            return false;
        }

        bool initialized = false;
        try {
            initialized = initializedFuture.get();
        } catch (const std::future_error &error) {
            setLastError(
                std::string("Camera startup did not complete: ") + error.what());
        }
        if (!initialized && captureThread_.joinable()) {
            captureThread_.join();
        }
        return initialized;
    }

    void cancelPendingStart() { cancelStart_.store(true, std::memory_order_release); }

    void stopCapture() {
        capturing_.store(false, std::memory_order_release);

        ComPtr<IMFSourceReader> reader;
        ComPtr<SourceReaderCallback> callback;
        {
            std::lock_guard<std::mutex> lock(activeSourceMutex_);
            reader = activeReader_;
            callback = activeCallback_;
        }
        if (callback) {
            callback->cancel();
        }
        if (reader) {
            reader->Flush(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
        }

        if (captureThread_.joinable()) {
            if (captureThread_.get_id() == std::this_thread::get_id()) {
                captureThread_.detach();
            } else {
                captureThread_.join();
            }
        }

        std::lock_guard<std::mutex> lock(activeSourceMutex_);
        activeReader_.Reset();
        activeSource_.Reset();
        activeCallback_.Reset();
    }

    bool isCapturing() const {
        return capturing_.load(std::memory_order_acquire);
    }

    std::string lastError() const {
        std::lock_guard<std::mutex> lock(errorMutex_);
        return lastError_;
    }

  private:
    void setLastError(std::string error) {
        std::lock_guard<std::mutex> lock(errorMutex_);
        lastError_ = std::move(error);
    }

    bool copySampleToFrame(IMFSample *sample,
                           int width,
                           int height,
                           LONG defaultStride,
                           int64_t timestamp,
                           CapturedFrame &frame) {
        if (!sample || width <= 0 || height <= 0) {
            return false;
        }

        ComPtr<IMFMediaBuffer> buffer;
        HRESULT hr = sample->ConvertToContiguousBuffer(buffer.GetAddressOf());
        if (FAILED(hr) || !buffer) {
            return false;
        }

        frame = CapturedFrame{};
        frame.width = width;
        frame.height = height;
        frame.stride = width * 4;
        frame.timestamp = timestamp > 0 ? timestamp : steadyTimestamp100ns();
        frame.format = CapturedFrame::Format::BGRA;
        frame.data.resize(
            static_cast<size_t>(frame.stride) * static_cast<size_t>(frame.height));

        BYTE *topScanline = nullptr;
        LONG sourceStride = 0;
        ComPtr<IMF2DBuffer> buffer2d;
        if (SUCCEEDED(buffer.As(&buffer2d)) && buffer2d &&
            SUCCEEDED(buffer2d->Lock2D(&topScanline, &sourceStride))) {
            const bool validStride = topScanline &&
                std::llabs(static_cast<int64_t>(sourceStride)) >= frame.stride;
            if (validStride) {
                for (int y = 0; y < frame.height; ++y) {
                    const BYTE *sourceRow =
                        topScanline + static_cast<ptrdiff_t>(y) * sourceStride;
                    BYTE *destinationRow =
                        frame.data.data() + static_cast<size_t>(y) * frame.stride;
                    std::memcpy(destinationRow, sourceRow, static_cast<size_t>(frame.stride));
                }
            }
            buffer2d->Unlock2D();
            if (!validStride) {
                return false;
            }
        } else {
            BYTE *data = nullptr;
            DWORD maximumLength = 0;
            DWORD currentLength = 0;
            hr = buffer->Lock(&data, &maximumLength, &currentLength);
            if (FAILED(hr) || !data) {
                return false;
            }

            sourceStride = defaultStride != 0 ? defaultStride : frame.stride;
            const size_t absoluteStride = static_cast<size_t>(
                std::llabs(static_cast<int64_t>(sourceStride)));
            const size_t requiredLength =
                absoluteStride * static_cast<size_t>(std::max(0, frame.height - 1)) +
                static_cast<size_t>(frame.stride);
            const bool validBuffer =
                absoluteStride >= static_cast<size_t>(frame.stride) &&
                currentLength >= requiredLength;
            if (validBuffer) {
                const BYTE *topRow = sourceStride >= 0
                    ? data
                    : data + absoluteStride * static_cast<size_t>(frame.height - 1);
                for (int y = 0; y < frame.height; ++y) {
                    const BYTE *sourceRow =
                        topRow + static_cast<ptrdiff_t>(y) * sourceStride;
                    BYTE *destinationRow =
                        frame.data.data() + static_cast<size_t>(y) * frame.stride;
                    std::memcpy(destinationRow, sourceRow, static_cast<size_t>(frame.stride));
                }
            }
            buffer->Unlock();
            if (!validBuffer) {
                return false;
            }
        }

        for (size_t pixel = 3; pixel < frame.data.size(); pixel += 4) {
            frame.data[pixel] = 255;
        }
        return true;
    }

    void captureLoop(const std::string &deviceId,
                     int requestedWidth,
                     int requestedHeight,
                     int requestedFps,
                     FrameCallback callback,
                     std::promise<bool> initializedPromise) {
        bool initializationReported = false;
        auto reportInitialization = [&](bool success) {
            if (!initializationReported) {
                initializedPromise.set_value(success);
                initializationReported = true;
            }
        };
        auto failInitialization = [&](const std::string &message) {
            setLastError(message);
            spdlog::warn("[CameraCapture] {}", message);
            reportInitialization(false);
        };

        ScopedComApartment apartment;
        if (!apartment.usable()) {
            failInitialization(
                "COM initialization failed (" + hresultText(apartment.result()) + ")");
            return;
        }
        if (deviceId.rfind(kDirectShowIdPrefix, 0) == 0) {
            directShowLoop(deviceId.substr(sizeof(kDirectShowIdPrefix) - 1), requestedWidth, requestedHeight,
                           callback, reportInitialization, failInitialization, initializationReported);
            return;
        }
        ScopedMediaFoundation mediaFoundation;
        if (!mediaFoundation.started()) {
            failInitialization(
                "Media Foundation startup failed (" +
                hresultText(mediaFoundation.result()) + ")");
            return;
        }

        const std::wstring deviceIdWide = utf8ToWide(deviceId);
        if (deviceIdWide.empty()) {
            failInitialization("The selected camera identifier is invalid");
            return;
        }

        ComPtr<IMFAttributes> sourceAttributes;
        HRESULT hr = MFCreateAttributes(sourceAttributes.GetAddressOf(), 2);
        if (SUCCEEDED(hr)) {
            hr = sourceAttributes->SetGUID(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        }
        if (SUCCEEDED(hr)) {
            hr = sourceAttributes->SetString(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,
                deviceIdWide.c_str());
        }
        if (FAILED(hr)) {
            failInitialization("Camera source setup failed (" + hresultText(hr) + ")");
            return;
        }

        ComPtr<IMFMediaSource> source;
        hr = MFCreateDeviceSource(sourceAttributes.Get(), source.GetAddressOf());
        if (FAILED(hr) || !source) {
            failInitialization(
                "Could not open the selected camera (" + hresultText(hr) +
                "). Check Windows camera privacy settings and whether another app owns the device.");
            return;
        }

        ComPtr<SourceReaderCallback> sampleCallback =
            Microsoft::WRL::Make<SourceReaderCallback>();
        if (!sampleCallback) {
            source->Shutdown();
            failInitialization("Could not allocate the camera reader callback");
            return;
        }

        ComPtr<IMFAttributes> readerAttributes;
        hr = MFCreateAttributes(readerAttributes.GetAddressOf(), 4);
        if (SUCCEEDED(hr)) {
            hr = readerAttributes->SetUINT32(
                MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
        }
        if (SUCCEEDED(hr)) {
            hr = readerAttributes->SetUINT32(
                MF_SOURCE_READER_DISCONNECT_MEDIASOURCE_ON_SHUTDOWN, TRUE);
        }
        if (SUCCEEDED(hr)) {
            hr = readerAttributes->SetUnknown(
                MF_SOURCE_READER_ASYNC_CALLBACK,
                sampleCallback.Get());
        }
        if (FAILED(hr)) {
            source->Shutdown();
            failInitialization("Camera reader setup failed (" + hresultText(hr) + ")");
            return;
        }

        ComPtr<IMFSourceReader> reader;
        hr = MFCreateSourceReaderFromMediaSource(
            source.Get(), readerAttributes.Get(), reader.GetAddressOf());
        if (FAILED(hr) || !reader) {
            source->Shutdown();
            failInitialization("Could not create a camera reader (" + hresultText(hr) + ")");
            return;
        }

        reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        hr = reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
        if (FAILED(hr)) {
            source->Shutdown();
            failInitialization("The camera has no readable video stream (" + hresultText(hr) + ")");
            return;
        }

        const auto choices = enumerateNativeTypes(
            reader.Get(),
            std::max(1, requestedWidth),
            std::max(1, requestedHeight),
            std::max(1, requestedFps));
        if (choices.empty()) {
            source->Shutdown();
            failInitialization("The camera reported no supported video formats");
            return;
        }

        ComPtr<IMFMediaType> outputType;
        const NativeMediaTypeChoice *selectedChoice = nullptr;
        HRESULT lastTypeError = MF_E_INVALIDMEDIATYPE;
        for (const auto &choice : choices) {
            outputType.Reset();
            lastTypeError = configureBgraOutput(reader.Get(), choice, outputType);
            if (SUCCEEDED(lastTypeError) && outputType) {
                selectedChoice = &choice;
                break;
            }
        }
        if (!selectedChoice || !outputType) {
            source->Shutdown();
            failInitialization(
                "The camera could not provide a BGRA video format (" +
                hresultText(lastTypeError) + ")");
            return;
        }

        UINT32 activeWidth = selectedChoice->width;
        UINT32 activeHeight = selectedChoice->height;
        MFGetAttributeSize(
            outputType.Get(), MF_MT_FRAME_SIZE, &activeWidth, &activeHeight);
        UINT32 storedStride = activeWidth * 4;
        outputType->GetUINT32(MF_MT_DEFAULT_STRIDE, &storedStride);
        LONG activeStride = static_cast<LONG>(storedStride);

        {
            std::lock_guard<std::mutex> lock(activeSourceMutex_);
            activeSource_ = source;
            activeReader_ = reader;
            activeCallback_ = sampleCallback;
        }
        setLastError({});
        capturing_.store(true, std::memory_order_release);

        const double activeFps = selectedChoice->fpsDenominator > 0
            ? static_cast<double>(selectedChoice->fpsNumerator) /
                static_cast<double>(selectedChoice->fpsDenominator)
            : 0.0;
        spdlog::info(
            "[CameraCapture] Opening {}x{} at {:.2f} fps; waiting for first frame",
            activeWidth,
            activeHeight,
            activeFps);

        const auto firstFrameDeadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(8);
        hr = reader->ReadSample(
            MF_SOURCE_READER_FIRST_VIDEO_STREAM,
            0,
            nullptr,
            nullptr,
            nullptr,
            nullptr);
        if (FAILED(hr)) {
            failInitialization(cameraReadError(hr, true));
            capturing_.store(false, std::memory_order_release);
        }

        while (capturing_.load(std::memory_order_acquire)) {
            SourceReaderSampleEvent event;
            const SourceReaderWaitResult waitResult =
                sampleCallback->waitForSample(event, std::chrono::milliseconds(200));
            if (waitResult == SourceReaderWaitResult::Cancelled) {
                break;
            }
            if (waitResult == SourceReaderWaitResult::Timeout) {
                if (!initializationReported && cancelStart_.load(std::memory_order_acquire)) {
                    failInitialization("Camera start was cancelled");
                    break;
                }
                if (!initializationReported &&
                    std::chrono::steady_clock::now() >= firstFrameDeadline) {
                    failInitialization(
                        "The camera did not deliver a frame within 8 seconds. It may be installed but inactive, disconnected, or already in use by another app. Start the camera source, close the other app, or choose a different camera, then try again.");
                    break;
                }
                continue;
            }

            hr = event.status;
            if (FAILED(hr)) {
                if (capturing_.load(std::memory_order_acquire)) {
                    const std::string message =
                        cameraReadError(hr, !initializationReported);
                    if (!initializationReported) {
                        failInitialization(message);
                    } else {
                        setLastError(message);
                        spdlog::warn("[CameraCapture] {}", message);
                    }
                }
                break;
            }
            if ((event.flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
                if (capturing_.load(std::memory_order_acquire)) {
                    const std::string message = initializationReported
                        ? "The camera video stream ended"
                        : "The selected camera ended its video stream before delivering a frame";
                    if (!initializationReported) {
                        failInitialization(message);
                    } else {
                        setLastError(message);
                        spdlog::warn("[CameraCapture] {}", message);
                    }
                }
                break;
            }
            if ((event.flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
                ComPtr<IMFMediaType> changedType;
                if (SUCCEEDED(reader->GetCurrentMediaType(
                        MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                        changedType.GetAddressOf())) &&
                    changedType) {
                    MFGetAttributeSize(
                        changedType.Get(), MF_MT_FRAME_SIZE, &activeWidth, &activeHeight);
                    storedStride = activeWidth * 4;
                    changedType->GetUINT32(MF_MT_DEFAULT_STRIDE, &storedStride);
                    activeStride = static_cast<LONG>(storedStride);
                }
            }
            if (event.sample) {
                CapturedFrame frame;
                if (!copySampleToFrame(
                        event.sample.Get(),
                        static_cast<int>(activeWidth),
                        static_cast<int>(activeHeight),
                        activeStride,
                        event.timestamp,
                        frame)) {
                    spdlog::warn("[CameraCapture] Could not copy a camera frame");
                } else {
                    if (!initializationReported) {
                        setLastError({});
                        reportInitialization(true);
                        spdlog::info(
                            "[CameraCapture] Started {}x{} at {:.2f} fps after receiving the first frame",
                            activeWidth,
                            activeHeight,
                            activeFps);
                    }

                    if (callback) {
                        try {
                            callback(std::move(frame));
                        } catch (const std::exception &error) {
                            spdlog::warn("[CameraCapture] Frame callback failed: {}", error.what());
                        } catch (...) {
                            spdlog::warn("[CameraCapture] Frame callback failed with an unknown exception");
                        }
                    }
                }
            }

            if (capturing_.load(std::memory_order_acquire)) {
                hr = reader->ReadSample(
                    MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                    0,
                    nullptr,
                    nullptr,
                    nullptr,
                    nullptr);
                if (FAILED(hr)) {
                    const std::string message =
                        cameraReadError(hr, !initializationReported);
                    if (!initializationReported) {
                        failInitialization(message);
                    } else {
                        setLastError(message);
                        spdlog::warn("[CameraCapture] {}", message);
                    }
                    break;
                }
            }
        }

        if (!initializationReported) {
            if (lastError().empty()) {
                setLastError("The selected camera stopped before delivering a usable frame");
            }
            reportInitialization(false);
        }
        capturing_.store(false, std::memory_order_release);
        sampleCallback->cancel();
        reader->Flush(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
        source->Shutdown();
        {
            std::lock_guard<std::mutex> lock(activeSourceMutex_);
            activeReader_.Reset();
            activeSource_.Reset();
            activeCallback_.Reset();
        }
        spdlog::info("[CameraCapture] Stopped");
    }

    // Fork: capture a DirectShow-only camera. Runs on the capture thread.
    void directShowLoop(const std::string &displayNameUtf8,
                        int requestedWidth,
                        int requestedHeight,
                        const FrameCallback &callback,
                        const std::function<void(bool)> &reportInitialization,
                        const std::function<void(const std::string &)> &failInitialization,
                        const bool &initializationReported) {
        const std::wstring displayName = utf8ToWide(displayNameUtf8);
        ComPtr<IBindCtx> bindContext;
        ComPtr<IMoniker> moniker;
        ComPtr<IBaseFilter> source;
        ULONG eaten = 0;
        HRESULT hr = CreateBindCtx(0, &bindContext);
        if (SUCCEEDED(hr)) hr = MkParseDisplayName(bindContext.Get(), displayName.c_str(), &eaten, &moniker);
        if (SUCCEEDED(hr)) hr = moniker->BindToObject(bindContext.Get(), nullptr, IID_PPV_ARGS(&source));
        if (FAILED(hr) || !source) {
            failInitialization("Could not open the selected camera (" + hresultText(hr) +
                               "). If it is OBS Virtual Camera, check that OBS is installed and try again.");
            return;
        }

        ComPtr<IGraphBuilder> graph;
        ComPtr<ICaptureGraphBuilder2> builder;
        ComPtr<IBaseFilter> grabberFilter;
        ComPtr<IBaseFilter> nullRenderer;
        ComPtr<ISampleGrabber> grabber;
        hr = CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph));
        if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&builder));
        if (SUCCEEDED(hr)) hr = builder->SetFiltergraph(graph.Get());
        if (SUCCEEDED(hr)) hr = CoCreateInstance(kClsidSampleGrabber, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&grabberFilter));
        if (SUCCEEDED(hr)) hr = grabberFilter.As(&grabber);
        if (SUCCEEDED(hr)) hr = CoCreateInstance(kClsidNullRenderer, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&nullRenderer));
        if (SUCCEEDED(hr)) hr = graph->AddFilter(source.Get(), L"Camera");
        if (SUCCEEDED(hr)) hr = graph->AddFilter(grabberFilter.Get(), L"Grabber");
        if (SUCCEEDED(hr)) hr = graph->AddFilter(nullRenderer.Get(), L"Null");
        if (SUCCEEDED(hr)) {
            AM_MEDIA_TYPE wanted{};
            // NV12 first: it is what OBS Virtual Camera sends, and asking for
            // RGB32 makes DirectShow insert a converter that passes no frames.
            wanted.majortype = MEDIATYPE_Video;
            wanted.subtype = MEDIASUBTYPE_NV12;
            hr = grabber->SetMediaType(&wanted);
        }
        if (FAILED(hr)) {
            failInitialization("Could not set up DirectShow capture (" + hresultText(hr) + ")");
            return;
        }
        selectDirectShowFormat(builder.Get(), source.Get(), requestedWidth, requestedHeight);
        hr = builder->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, source.Get(),
                                   grabberFilter.Get(), nullRenderer.Get());
        if (FAILED(hr)) {
            // Some software sources do not label their pin as a capture pin.
            hr = builder->RenderStream(nullptr, &MEDIATYPE_Video, source.Get(),
                                       grabberFilter.Get(), nullRenderer.Get());
        }
        if (FAILED(hr)) {
            // Sources without NV12: let DirectShow convert to RGB32.
            AM_MEDIA_TYPE rgb{};
            rgb.majortype = MEDIATYPE_Video;
            rgb.subtype = MEDIASUBTYPE_RGB32;
            grabber->SetMediaType(&rgb);
            hr = builder->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, source.Get(),
                                       grabberFilter.Get(), nullRenderer.Get());
            if (FAILED(hr)) {
                hr = builder->RenderStream(nullptr, &MEDIATYPE_Video, source.Get(),
                                           grabberFilter.Get(), nullRenderer.Get());
            }
        }
        if (FAILED(hr)) {
            failInitialization("The camera would not connect (" + hresultText(hr) +
                               "). It may be in use by another app, or its source is not started.");
            return;
        }

        AM_MEDIA_TYPE connected{};
        int width = 0, height = 0;
        bool bottomUp = false;
        bool nv12 = false;
        if (SUCCEEDED(grabber->GetConnectedMediaType(&connected))) {
            nv12 = connected.subtype == MEDIASUBTYPE_NV12;
            if (connected.formattype == FORMAT_VideoInfo && connected.pbFormat &&
                connected.cbFormat >= sizeof(VIDEOINFOHEADER)) {
                const auto *header = reinterpret_cast<const VIDEOINFOHEADER *>(connected.pbFormat);
                width = header->bmiHeader.biWidth;
                height = std::abs(header->bmiHeader.biHeight);
                bottomUp = !nv12 && header->bmiHeader.biHeight > 0;
            }
            freeMediaTypeContents(connected);
        }
        if (width <= 0 || height <= 0) {
            failInitialization("The camera did not report a usable picture size");
            return;
        }

        DirectShowFrameSink sink(width, height, bottomUp, nv12);
        grabber->SetBufferSamples(FALSE);
        grabber->SetOneShot(FALSE);
        grabber->SetCallback(&sink, 1);
        // No reference clock. With one, the null renderer schedules each frame
        // by its timestamp and holds frames back; without it they pass straight
        // through as the camera produces them.
        ComPtr<IMediaFilter> mediaFilter;
        if (SUCCEEDED(graph.As(&mediaFilter)) && mediaFilter) mediaFilter->SetSyncSource(nullptr);
        ComPtr<IMediaControl> control;
        hr = graph.As(&control);
        if (SUCCEEDED(hr)) hr = control->Run();
        if (FAILED(hr)) {
            grabber->SetCallback(nullptr, 1);
            failInitialization("The camera would not start (" + hresultText(hr) + ")");
            return;
        }

        setLastError({});
        capturing_.store(true, std::memory_order_release);
        spdlog::info("[CameraCapture] DirectShow camera opened at {}x{} ({}); waiting for first frame",
                     width, height, nv12 ? "NV12" : "RGB32");
        const auto firstFrameDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (capturing_.load(std::memory_order_acquire)) {
            CapturedFrame frame;
            if (!sink.wait(frame, std::chrono::milliseconds(200))) {
                if (!initializationReported && cancelStart_.load(std::memory_order_acquire)) {
                    failInitialization("Camera start was cancelled");
                    break;
                }
                if (!initializationReported && std::chrono::steady_clock::now() > firstFrameDeadline) {
                    OAFilterState state = State_Stopped;
                    const HRESULT stateHr = control->GetState(0, &state);
                    spdlog::warn("[CameraCapture] DirectShow: no usable frame; callbacks={} lastLength={} needed={} graphState={} ({})",
                                 sink.callbacks(), sink.lastLength(), static_cast<long long>(width) * height * 4,
                                 static_cast<int>(state), hresultText(stateHr));
                    failInitialization("The camera opened but sent no picture within 8 seconds. "
                                       "For OBS Virtual Camera, press Start Virtual Camera in OBS, then try again.");
                    break;
                }
                continue;
            }
            if (!initializationReported) {
                setLastError({});
                reportInitialization(true);
                spdlog::info("[CameraCapture] DirectShow camera started at {}x{}", width, height);
            }
            if (callback) {
                try {
                    callback(std::move(frame));
                } catch (const std::exception &error) {
                    spdlog::warn("[CameraCapture] Frame callback failed: {}", error.what());
                } catch (...) {
                    spdlog::warn("[CameraCapture] Frame callback failed with an unknown exception");
                }
            }
        }
        if (!initializationReported) {
            if (lastError().empty()) setLastError("The selected camera stopped before delivering a usable frame");
            reportInitialization(false);
        }
        capturing_.store(false, std::memory_order_release);
        control->Stop();
        grabber->SetCallback(nullptr, 1);
        spdlog::info("[CameraCapture] DirectShow camera stopped");
    }

    std::atomic<bool> capturing_{false};
    std::atomic<bool> cancelStart_{false};  // Fork: see cancelPendingStart()
    std::thread captureThread_;
    mutable std::mutex activeSourceMutex_;
    ComPtr<IMFMediaSource> activeSource_;
    ComPtr<IMFSourceReader> activeReader_;
    ComPtr<SourceReaderCallback> activeCallback_;
    mutable std::mutex errorMutex_;
    std::string lastError_;
};

#else

class CameraCapture::Impl {
  public:
    std::vector<WindowInfo> enumerateCameras() { return {}; }
    std::vector<CameraMode> enumerateModes(const std::string &) { return {}; }
    bool startCapture(const std::string &, int, int, int, FrameCallback) { return false; }
    void cancelPendingStart() {}
    void stopCapture() {}
    bool isCapturing() const { return false; }
    std::string lastError() const { return "Camera capture is only available on Windows"; }
};

#endif

CameraCapture::CameraCapture()
    : impl_(std::make_unique<Impl>()) {}

CameraCapture::~CameraCapture() {
    stopCapture();
}

std::vector<WindowInfo> CameraCapture::getCameras() {
    return impl_->enumerateCameras();
}

std::vector<CameraMode> CameraCapture::getModes(const std::string &deviceId) {
    return impl_->enumerateModes(deviceId);
}

bool CameraCapture::startCapture(const std::string &deviceId, int width, int height, int fps) {
    return impl_->startCapture(deviceId, width, height, fps, frameCallback_);
}

void CameraCapture::stopCapture() {
    impl_->stopCapture();
}

void CameraCapture::cancelPendingStart() {
    impl_->cancelPendingStart();
}

bool CameraCapture::isCapturing() const {
    return impl_->isCapturing();
}

std::string CameraCapture::lastError() const {
    return impl_->lastError();
}

void CameraCapture::setFrameCallback(FrameCallback cb) {
    frameCallback_ = std::move(cb);
}

}  // namespace versus::video
