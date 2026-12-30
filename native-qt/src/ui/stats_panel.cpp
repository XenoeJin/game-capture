#include "versus/ui/stats_panel.h"

#include <algorithm>

#include <QHeaderView>
#include <QVBoxLayout>

namespace versus::ui {

StatsPanel::StatsPanel(QWidget *parent)
    : QWidget(parent) {
    setupUI();
}

void StatsPanel::setupUI() {
    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);

    auto *titleLabel = new QLabel("Live Statistics:", this);
    QFont titleFont = titleLabel->font();
    titleFont.setBold(true);
    titleLabel->setFont(titleFont);
    mainLayout->addWidget(titleLabel);

    auto *gridLayout = new QGridLayout();
    gridLayout->setColumnStretch(0, 1);
    gridLayout->setColumnStretch(1, 1);
    gridLayout->setSpacing(4);

    auto createLabel = [this](const QString &text) {
        auto *label = new QLabel(text, this);
        label->setStyleSheet("color: #888888;");
        return label;
    };

    auto createValue = [this]() {
        auto *label = new QLabel("-", this);
        return label;
    };

    int row = 0;

    // Video Bitrate
    gridLayout->addWidget(createLabel("Video Bitrate:"), row, 0);
    videoBitrateValue_ = createValue();
    gridLayout->addWidget(videoBitrateValue_, row++, 1);

    // Audio Bitrate
    gridLayout->addWidget(createLabel("Audio Bitrate:"), row, 0);
    audioBitrateValue_ = createValue();
    gridLayout->addWidget(audioBitrateValue_, row++, 1);

    // Frame Rate
    gridLayout->addWidget(createLabel("Frame Rate:"), row, 0);
    frameRateValue_ = createValue();
    gridLayout->addWidget(frameRateValue_, row++, 1);

    // Resolution
    gridLayout->addWidget(createLabel("Resolution:"), row, 0);
    resolutionValue_ = createValue();
    gridLayout->addWidget(resolutionValue_, row++, 1);

    // Codec
    gridLayout->addWidget(createLabel("Codec:"), row, 0);
    codecValue_ = createValue();
    gridLayout->addWidget(codecValue_, row++, 1);

    // Encoder
    gridLayout->addWidget(createLabel("Encoder:"), row, 0);
    encoderValue_ = createValue();
    gridLayout->addWidget(encoderValue_, row++, 1);

    // RTT
    gridLayout->addWidget(createLabel("RTT:"), row, 0);
    rttValue_ = createValue();
    rttValue_->setObjectName("rttValue");
    rttValue_->setAccessibleName("Round-trip network latency");
    rttValue_->setToolTip("Highest round-trip time from recent viewer video reports.");
    gridLayout->addWidget(rttValue_, row++, 1);

    mainLayout->addLayout(gridLayout);

    // Fork: every connection, one per row.
    connectionsTitle_ = new QLabel("Connections:", this);
    connectionsTitle_->setFont(titleFont);
    connectionsTitle_->setContentsMargins(0, 12, 0, 0);
    mainLayout->addWidget(connectionsTitle_);
    connectionsTable_ = new QTableWidget(0, 10, this);
    connectionsTable_->setObjectName("connectionsTable");
    connectionsTable_->setHorizontalHeaderLabels(
        {"Viewer", "Role", "Route", "Quality", "Video", "Audio", "Video kbps", "Delay ms", "Loss %", "Resent"});
    connectionsTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    connectionsTable_->verticalHeader()->hide();
    connectionsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    connectionsTable_->setSelectionMode(QAbstractItemView::NoSelection);
    connectionsTable_->setFocusPolicy(Qt::NoFocus);
    connectionsTable_->setToolTip("Route: how the stream reaches this connection. Quality: full, or the 640x360 room stream. "
                                  "Video and Audio: whether it is receiving each. Delay: round trip from its video reports.");
    mainLayout->addWidget(connectionsTable_);
}

void StatsPanel::updateStats(const StreamStats &stats) {
    // Fork: the measured figure is everything sent, added up over all viewers. With more than one
    // viewer, show what a single viewer gets first, which is what the bitrate setting controls.
    auto bitrateText = [](double total, bool isTarget, double perViewer, int viewers, const QString &set) {
        if (isTarget) return QString::number(total, 'f', 0) + " kbps target";
        QString text = viewers > 1 && perViewer > 0
            ? QString("%1 kbps per viewer  |  %2 kbps total to %3 viewers")
                  .arg(perViewer, 0, 'f', 0).arg(total, 0, 'f', 0).arg(viewers)
            : QString::number(total, 'f', 0) + " kbps";
        if (!set.isEmpty()) text += QString("   (set: %1)").arg(set);
        return text;
    };
    videoBitrateValue_->setText(bitrateText(stats.videoBitrate, stats.videoBitrateIsTarget, stats.videoPerViewer,
        stats.videoViewers, stats.videoSetKbps > 0 ? QString("%1 kbps").arg(stats.videoSetKbps) : QString()));
    audioBitrateValue_->setText(bitrateText(stats.audioBitrate, stats.audioBitrateIsTarget, stats.audioPerViewer,
        stats.audioViewers, stats.audioSetKbps > 0
            ? QString("%1 kbps%2").arg(stats.audioSetKbps).arg(stats.audioRed ? ", sent twice by RED" : "")
            : QString()));
    const bool listConnections = connectionsTable_->rowCount() > 0;
    connectionsTitle_->setVisible(listConnections);
    connectionsTable_->setVisible(listConnections);
    if (listConnections) {
        const int rows = std::min(connectionsTable_->rowCount(), 10);
        connectionsTable_->setFixedHeight(connectionsTable_->horizontalHeader()->height() +
                                          rows * connectionsTable_->verticalHeader()->defaultSectionSize() + 4);
    }
    QString rate = QString::number(stats.frameRate, 'f', 1) +
        (stats.frameRateIsTarget ? " fps target" : " fps");
    if (stats.captureRate >= 0)
        rate += tr(" / %1 captured").arg(stats.captureRate, 0, 'f', 1);
    if (stats.newPictureRate >= 0)
        rate += tr(" / %1 new").arg(stats.newPictureRate, 0, 'f', 1);
    // Fork: a frozen source still shows a full frame rate, so say when the picture has stopped changing.
    const bool frozen = stats.pictureUnchangedSeconds >= 5.0 && !stats.audioOnly;
    if (frozen)
        rate += tr("\nPicture unchanged for %1 s. Normal for a still image; otherwise check the source.")
                    .arg(stats.pictureUnchangedSeconds, 0, 'f', 0);
    frameRateValue_->setStyleSheet(frozen ? QStringLiteral("color: #f1c40f; font-weight: bold;") : QString());
    frameRateValue_->setText(rate);
    frameRateValue_->setToolTip(stats.captureRate >= 0 && !stats.audioOnly
        ? tr("Output can repeat frames. Captured counts frames arriving from the source per second, including identical pictures. New counts only pictures that differ from the one before.")
        : stats.newPictureRate >= 0 && !stats.audioOnly
            ? tr("Output can repeat frames. New counts only pictures that differ from the one before.")
            : QString());
    resolutionValue_->setText(QString::number(stats.width) + "x" + QString::number(stats.height));
    if (stats.audioOnly) {
        videoBitrateValue_->setText("-");
        frameRateValue_->setText("-");
        resolutionValue_->setText("-");
    }
    codecValue_->setText(QString::fromStdString(stats.codec));
    encoderValue_->setText(QString::fromStdString(stats.encoder));
    updateRttColor(stats.rtt);
}

void StatsPanel::clear() {
    videoBitrateValue_->setText("-");
    audioBitrateValue_->setText("-");
    frameRateValue_->setText("-");
    frameRateValue_->setToolTip({});
    resolutionValue_->setText("-");
    codecValue_->setText("-");
    encoderValue_->setText("-");
    updateRttColor(-1);
    connectionsTable_->setRowCount(0);
    connectionsTitle_->setVisible(false);
    connectionsTable_->setVisible(false);
}

void StatsPanel::updateRttColor(double rtt) {
    if (rtt < 0) {
        rttValue_->setText("-");
        rttValue_->setStyleSheet("");
        rttValue_->setAccessibleDescription("No recent round-trip measurement.");
        return;
    }
    QString color;
    QString severity;
    if (rtt > 200) {
        color = "#ff6673";
        severity = "Poor";
    } else if (rtt > 100) {
        color = "#f0c95a";
        severity = "Caution";
    } else {
        color = "#4bd98a";
        severity = "Good";
    }
    rttValue_->setText(QString("%1 ms (%2)")
        .arg(rtt < 1.0 ? QStringLiteral("<1") : QString::number(rtt, 'f', 0))
        .arg(severity));
    rttValue_->setAccessibleDescription(QString("Network latency is %1.").arg(severity));
    rttValue_->setStyleSheet(QString("color: %1;").arg(color));
}

}  // namespace versus::ui
