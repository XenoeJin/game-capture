#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "versus/video/window_capture.h"

namespace versus::video {

// Fork: one picture size and frame rate a camera can deliver.
struct CameraMode {
    int width = 0;
    int height = 0;
    double fps = 0.0;
};

class CameraCapture {
  public:
    using FrameCallback = std::function<void(CapturedFrame)>;

    CameraCapture();
    ~CameraCapture();

    std::vector<WindowInfo> getCameras();
    // Fork: what the camera itself offers; empty when it cannot be read.
    std::vector<CameraMode> getModes(const std::string &deviceId);

    bool startCapture(const std::string &deviceId, int width, int height, int fps);
    void stopCapture();
    // Fork: ends a startCapture() that is still waiting for the camera's first picture, from another
    // thread. startCapture() then returns false within about 200 ms instead of after 8 seconds.
    void cancelPendingStart();
    bool isCapturing() const;
    std::string lastError() const;

    void setFrameCallback(FrameCallback cb);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    FrameCallback frameCallback_;
};

}  // namespace versus::video
