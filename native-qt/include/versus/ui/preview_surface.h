#pragma once

#include <QWidget>

#include <atomic>
#include <memory>

#include "versus/video/window_capture.h"

namespace versus::ui {

// Fork: a preview drawn by the graphics card. Captured frames are handed over as
// they arrive, uploaded as a texture, scaled by the GPU and presented in step
// with the display, on a thread of its own so the interface is never held up.
// Windows only; elsewhere it is an empty widget that never reports a picture.
class PreviewSurface final : public QWidget {
  public:
    explicit PreviewSurface(QWidget *parent = nullptr);
    ~PreviewSurface() override;

    // Any thread. Only BGRA frames are drawn; others are ignored.
    void submit(std::shared_ptr<const video::CapturedFrame> frame);
    // Forget the current picture (source changed or stopped).
    void clear();

    // True while frames have arrived within the last second.
    bool hasRecentPicture() const;
    // Pictures put on screen per second, measured over the last second.
    double presentedFps() const;
    // Milliseconds of the render thread's time spent per picture (upload, draw), recent average.
    double renderMsPerFrame() const;

    QPaintEngine *paintEngine() const override;

  protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace versus::ui
