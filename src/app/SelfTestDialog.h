// Montage — Help › Hardware Self-Test…: the hardware self-test (render/SelfTest.h) run from the app, with the parts
// only the app has: each clip also played through a Program monitor's own player at normal speed (its preview scale
// and GPU setting) and the frames shown counted; the HDR viewer asked what it shows on this display; the audio device
// chosen in Monitoring measured as it is set; the control surfaces Montage has open reported by Montage (not asked
// again). The report is shown, copied or saved, to attach to an issue.
#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QPointer>
#include <atomic>
#include <memory>
#include <thread>

#include "render/SelfTest.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTemporaryDir;
class QTimer;

namespace montage {

class MainWindow;
class PlaybackController;
class ViewerWidget;

class SelfTestDialog : public QDialog {
    Q_OBJECT
public:
    explicit SelfTestDialog(MainWindow* window);
    ~SelfTestDialog() override;

    // What is run (as the dialog's own choices; tests make the clips small and short).
    void setPictureSize(int width, int height);
    void setSeconds(double seconds);
    void setClick(bool on);
    void start();
    void stop();
    bool running() const { return stage_ != Stage::Idle; }
    const selftest::Report& report() const { return report_; }
    bool saveTo(const QString& path, QString* error = nullptr) const;

signals:
    void finished();

protected:
    void closeEvent(QCloseEvent* e) override;

private:
    enum class Stage { Idle, Clips, Playing, Hdr, Rest };
    selftest::Options options() const;
    void progress(const QString& step, double fraction);
    void startWorker(std::function<void()> work);
    void workerDone();
    void playNext();
    void tick();
    void startHdr();
    void finish();
    void addAppControls();

    MainWindow* window_;
    QComboBox* size_ = nullptr;
    QCheckBox* playback_ = nullptr;
    QCheckBox* audio_ = nullptr;
    QCheckBox* click_ = nullptr;
    QCheckBox* controls_ = nullptr;
    QLabel* step_ = nullptr;
    QProgressBar* bar_ = nullptr;
    QPlainTextEdit* text_ = nullptr;
    QPushButton* run_ = nullptr;
    QPushButton* stop_ = nullptr;
    QPushButton* save_ = nullptr;
    QPushButton* copy_ = nullptr;
    QTimer* timer_ = nullptr;

    int width_ = 3840, height_ = 2160;
    double seconds_ = 3;
    Stage stage_ = Stage::Idle;
    selftest::Options running_;
    selftest::Report report_;
    std::unique_ptr<QTemporaryDir> folder_;
    std::atomic<bool> cancel_{false};
    std::thread worker_;
    std::function<void()> afterWorker_;
    // The clip playing (Stage::Playing) and the viewer asked about HDR (Stage::Hdr).
    size_t clip_ = 0;
    QPointer<PlaybackController> player_;
    bool warm_ = false, playing_ = false;
    int shown_ = 0;
    QElapsedTimer clock_;
    QPointer<ViewerWidget> viewer_;
};

}  // namespace montage
