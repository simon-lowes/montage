// Montage — the Blackmagic Speed Editor and DaVinci Resolve Editor Keyboard (control/SpeedEditor.h) as their maker's software uses
// them, over USB or Bluetooth: found when plugged in or paired (looked for every few seconds), authenticated and kept
// so, then
//
//   JOG, SHTL, SCRL   the wheel moves the playhead a frame a step, shuttles (a quarter to 32 times speed either way,
//                     by how far it is turned), or scrolls a quarter second a step; SOURCE and TIMELINE pick the monitor
//   TRIM IN, TRIM OUT, ROLL   the edit nearest the playhead selected for trimming its incoming side, its outgoing side
//                     or both, then trimmed with the wheel (ESC ends it); ROLL twice slides the clip at the playhead
//   SLIP SRC, SLIP DEST   the wheel slips the clip after or before the nearest edit
//   AUDIO LEVEL, TRANS DUR (held)   the wheel sets the level of the sound at the playhead (or the selected sound
//                     clips), or the length of the transition at the nearest edit
//   CUT, DIS, SMTH CUT   the nearest edit made a cut, a dissolve or a smooth cut (their lights show which it is)
//   CAM 1-9           the multicam clip's angle in the bank of nine they reach (cut at the playhead while playing, or with
//                     LIVE O/WR lit); LIVE O/WR held with CAM 1-3 picks the bank (angles 1-9, 10-18, 19-25)
//   VIDEO ONLY, AUDIO ONLY, SNAP   switches, lit while on
//   TIME CODE         timecode entry: digits typed (on the keyboard, 00 on its key) fill a timecode from the right
//                     ("1000" is 00:00:10:00), + or - first makes it a move by that much; DUR ENTER (or Enter) goes
//                     there, or in Trim mode trims the edit by a +/- length; Esc or TIME CODE again cancels it
//   F/TC              the readouts in timecode, or in feet and frames
//   CAM, DATE TIME, CLIP NAME   the media bin's clips in order of camera, date recorded or name
//   SHTL in Trim mode the edit trimmed as it plays at the shuttle's speed (dynamic trimming); back to the middle keeps it
//   the rest          the menu commands of the same name (source edits, In and Out, Ripple Delete, Split...); pressed
//                     twice, keys do what their brackets say (IN [CLR], ESC [UNDO], AUDIO LEVEL [MARK], TRANS [TITLE])
//
// Any key can do any menu command instead (setBinding). Resolve holds the device while it runs, so only one program
// can use it at a time.
#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "control/Hid.h"
#include "control/SpeedEditor.h"
#include "core/Model.h"

class QTimer;
class QWidget;

namespace montage {

class EditorState;
class PlaybackController;

class SpeedEditorControl : public QObject {
    Q_OBJECT
public:
    // What lives in the main window.
    struct Hooks {
        std::function<PlaybackController*()> controller;  // the monitor the wheel and STOP/PLAY drive
        std::function<void(bool source)> showMonitor;
        std::function<bool(int side)> selectEdit;         // trim mode on the nearest edit: 0 both, 1 outgoing, 2 incoming
        std::function<bool(FrameTime)> trimBy;            // the selected edit
        std::function<bool()> trimming;
        std::function<bool(int key, bool cut)> switchAngle;  // the angle of key 0-8 (CAM 1-9) in the bank
        std::function<int()> angle;                       // the current multicam clip's (-1: none)
        std::function<int()> bank;                        // the bank of nine angles the CAM keys reach
        std::function<bool(int bank)> setBank;
        std::function<bool(double speed)> shuttleTrim;     // the selected edit trimmed as it plays (0: stopped, kept)
        std::function<bool(const QString& field)> sortBin; // the media bin's clips in order of a field (core/MediaLog.h)
        // The devices there are (control/Hid.h's hidDevices() unless given: tests). Called on another thread, and it may
        // still run once the control is gone.
        std::function<std::vector<HidDeviceInfo>(uint16_t vendor, uint16_t product)> devices;
    };
    SpeedEditorControl(EditorState* state, QWidget* window, Hooks hooks, QObject* parent = nullptr);
    ~SpeedEditorControl() override;

    // Looks for a device now and every few seconds while on (and lets one go when turned off). Before the window has
    // been drawn, the first look waits until it has.
    void setEnabled(bool on);
    bool isEnabled() const { return enabled_; }
    bool isConnected() const { return device_ != nullptr; }
    QString deviceName() const { return name_; }
    QString lastError() const { return error_; }
    int batteryLevel() const { return battery_; }  // -1: not reported (on the cable)
    bool charging() const { return charging_; }
    // Opens a device already open (tests): authenticated, then used. False with the reason.
    bool attach(std::unique_ptr<HidDevice> device, const HidDeviceInfo& info, QString* error = nullptr);
    void detach();
    // An input report, as if the device sent it (the device's are handled so).
    void feed(const std::vector<uint8_t>& report);
    // Authenticates again (a timer does it before the device's time runs out).
    bool renew();

    // What a key does: a menu command's id, one of the built-in functions ("speed:jog", ...), or "" for nothing.
    QString binding(speed::Key k) const;
    static QString defaultBinding(speed::Key k);
    void setBinding(speed::Key k, const QString& what);  // what == defaultBinding(k) clears the change
    QJsonObject bindingChanges() const;                  // {key name: what}, the keys changed only
    void setBindingChanges(const QJsonObject& changes);
    static QStringList builtIns();
    static QString builtInLabel(const QString& id);
    // What a key does pressed twice ("" for nothing): only while it does its own thing.
    QString secondBinding(speed::Key k) const;

    // The wheel's mode (Key::Jog, Shuttle or Scroll) and the speed a shuttle position gives.
    speed::Key jogMode() const { return jogMode_; }
    void setJogMode(speed::Key mode);
    static double shuttleSpeed(int32_t position);
    // The lights as last sent.
    uint32_t leds() const { return ledsSent_; }
    uint8_t jogLeds() const { return jogLedsSent_; }
    bool liveOverwrite() const { return liveOverwrite_; }
    void refreshLeds();
    // Timecode entry (TIME CODE): what has been typed ("" while not entering) and whether it is under way.
    bool enteringTimecode() const { return entering_; }
    QString timecodeEntry() const { return entry_; }
    // What the typed entry means: a frame to go to, or (relative) a move by that many frames. False when nothing usable.
    static bool readTimecodeEntry(const QString& entry, Rational fps, FrameTime& frames, bool& relative);

signals:
    void connectionChanged();
    void batteryChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void startEntry();
    void typeEntry(const QString& text);
    void endEntry(bool go);
    void showEntry();
    void poll();
    void openOneOf(const std::vector<HidDeviceInfo>& listed);
    void lost();
    void keyDown(speed::Key k);
    void keyUp(speed::Key k);
    void run(const QString& what, speed::Key k);
    void runBuiltIn(const QString& id, speed::Key k);
    void jog(speed::JogMode mode, int32_t value);
    void turn(int steps);
    bool setEditTransition(const std::string& type);
    std::string editTransition() const;  // the nearest edit's: "" a cut, "?" none there
    bool targetEdit(Id& outgoing, Id& incoming, FrameTime& at) const;
    void startGesture();  // a new hold, slip or slide: one undo step, and the shuttle stopped
    void endTarget();
    void stopShuttle();
    bool wheelTurns() const;  // a target or trim takes the wheel's turns
    void syncWheelMode();
    void send(const std::vector<uint8_t>& report);

    EditorState* state_;
    QWidget* window_;
    Hooks hooks_;
    std::unique_ptr<HidDevice> device_;
    speed::Decoder decoder_;
    QString name_, error_;
    uint16_t product_ = 0;
    bool enabled_ = false;
    bool drawn_ = false;    // the window has been, once
    bool listing_ = false;  // the devices are being listed, on another thread
    QTimer* pollTimer_ = nullptr;
    QTimer* authTimer_ = nullptr;
    QTimer* ledTimer_ = nullptr;
    QTimer* deferTimer_ = nullptr;
    // Paths that would not open or authenticate, and when (tried again a little later).
    std::map<std::string, qint64> refused_;
    QElapsedTimer clock_;
    uint64_t generation_ = 0;  // which device opened the reports still queued come from
    int battery_ = -1;
    bool charging_ = false;
    std::map<speed::Key, QString> changes_;
    // Keys pressed twice.
    speed::Key lastKey_ = speed::Key::None;
    QElapsedTimer lastPress_;
    speed::Key deferred_ = speed::Key::None;
    // The wheel.
    speed::Key jogMode_ = speed::Key::Jog;
    int accumulated_ = 0;
    double shuttleSent_ = 0;
    QPointer<PlaybackController> shuttled_;  // the monitor the shuttle runs
    // The wheel's mode on the device: relative while a target or trim takes its turns, even in SHTL.
    speed::JogMode wheelModeSent_ = speed::JogMode::Relative2;
    bool wheelModeKnown_ = false;
    enum class Target { None, Slip, Slide, Level, TransitionDuration } target_ = Target::None;
    speed::Key holding_ = speed::Key::None;
    speed::Key liveHeld_ = speed::Key::None;  // LIVE O/WR down: a CAM key picks the bank (and it does not latch)
    bool bankPicked_ = false;
    Id targetClip_ = 0;
    Id rollClip_ = 0;  // the clip at the playhead when ROLL was pressed (ROLL twice slides it)
    bool second_ = false;  // a key's second press running
    int gesture_ = 0;  // each hold or slip one undo step
    QString group_;    // its undo group while on
    bool liveOverwrite_ = false;
    uint32_t ledsSent_ = 0;
    uint8_t jogLedsSent_ = 0;
    bool ledsKnown_ = false;
    bool entering_ = false;
    QString entry_;
    double trimShuttleSent_ = 0;  // the speed the shuttle trims at (0: not trimming)
};

}  // namespace montage
