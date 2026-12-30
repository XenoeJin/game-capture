#pragma once

#include <QWidget>
#include <QLabel>
#include <QGridLayout>
#include <QTableWidget>

namespace versus::ui {

struct StreamStats {
    bool audioOnly = false;
    double videoBitrate = 0.0;   // kbps
    bool videoBitrateIsTarget = false;
    bool audioBitrateIsTarget = false;
    double audioBitrate = 0.0;   // kbps
    double frameRate = 0.0;      // fps
    bool frameRateIsTarget = false;
    double captureRate = -1.0;
    double newPictureRate = -1.0;          // Fork: pictures per second that differ from the one before
    double pictureUnchangedSeconds = -1.0; // Fork: negative when unknown
    int width = 0;
    int height = 0;
    std::string codec;
    std::string encoder;
    double rtt = -1.0;           // ms, negative when unavailable
    int packetsLost = 0;
    // Fork: the bitrate rows show what one viewer gets beside the total sent to all of them, and
    // the value set in the app. Negative or zero when not known.
    double videoPerViewer = -1.0;  // kbps to one full-quality viewer
    double audioPerViewer = -1.0;  // kbps to one viewer
    int videoViewers = 0;
    int audioViewers = 0;
    int videoSetKbps = 0;
    int audioSetKbps = 0;
    bool audioRed = false;
};

class StatsPanel : public QWidget {
    Q_OBJECT

  public:
    explicit StatsPanel(QWidget *parent = nullptr);

    void updateStats(const StreamStats &stats);
    void clear();
    // Fork: one row per connection, filled by the main window while live.
    QTableWidget *connectionsTable() const { return connectionsTable_; }

  private:
    void setupUI();
    void updateRttColor(double rtt);

    QLabel *videoBitrateValue_ = nullptr;
    QLabel *audioBitrateValue_ = nullptr;
    QLabel *frameRateValue_ = nullptr;
    QLabel *resolutionValue_ = nullptr;
    QLabel *codecValue_ = nullptr;
    QLabel *encoderValue_ = nullptr;
    QLabel *rttValue_ = nullptr;
    QLabel *connectionsTitle_ = nullptr;
    QTableWidget *connectionsTable_ = nullptr;
};

}  // namespace versus::ui
