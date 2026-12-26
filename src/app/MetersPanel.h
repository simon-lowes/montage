// Montage — the Meters dock: the peak meters, with the loudness readout and the stereo analysis beneath. Docked as a
// narrow or short strip it is the meters first: what is beneath them scrolls, so the panel never sets the size of the
// window or of the panels beside it.
#pragma once

#include <QWidget>

class QScrollArea;

namespace montage {

class AudioAnalysisWidget;
class AudioMeterWidget;
class LoudnessReadout;

class MetersPanel : public QWidget {
public:
    // All three taken over.
    MetersPanel(AudioMeterWidget* bars, LoudnessReadout* loudness, AudioAnalysisWidget* analysis, QWidget* parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    bool event(QEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    void arrange();
    QWidget* bars_;
    QWidget* readouts_;
    LoudnessReadout* loudness_;
    QScrollArea* scroll_;
};

}  // namespace montage
