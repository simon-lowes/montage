// Montage — control over OSC (control/Osc.h): Bitfocus Companion (Stream Deck, Loupedeck, X-keys, Razer and other
// surfaces) through its generic OSC connection, TouchOSC, QLab, lighting desks and scripts send messages to a UDP port
// and Montage does what they say:
//
//   /montage/play  /montage/stop  /montage/playpause  /montage/rewind  /montage/forward  /montage/shuttle <-1|0|1>
//   /montage/step <frames>  /montage/goto <timecode | seconds>  /montage/start  /montage/end
//   /montage/previous_edit  /montage/next_edit  /montage/in  /montage/out  /montage/marker [name]  /montage/loop [0|1]
//   /montage/undo  /montage/redo  /montage/save  /montage/record
//   /montage/command/<menu>/<command>   any menu command (as Keyboard Shortcuts lists it, e.g. sequence/add_marker)
//   /montage/tool/<name> [json]         any agent tool on the open project (e.g. add_title '{"text":"Hi"}'), one undo step
//   /montage/track/<n>/volume <dB>  /mute [0|1]  /solo [0|1]  /pan <-1..1>   (audio track n, from 1)
//   /montage/master/volume <dB>
//   /adm/obj/<n>/azim, /elev, /dist, /aed, /x, /y, /z, /xy, /xyz, /gain, /mute   (ADM-OSC, control/AdmOsc.h: audio
//                                       object n, the n-th audio track made an object, moved as its panner would be)
//
// Feedback goes to the address messages came from, at the feedback port: /montage/state/playing, /timecode, /loop
// (all again whenever the sender or port changes), tools' answers as /montage/reply/<tool> to whoever asked, and
// errors as /montage/error. Montage's own feedback addresses are never answered (a feedback port pointed back at it
// would otherwise answer itself for ever). It listens on this computer only unless told to listen on the network, and
// runs agent tools only when they are allowed (any program that can send to the port could otherwise run them), and
// then only on the open project. On the network it takes a key: a sender on another computer sends
//   /montage/key <key>
// first (the key Montage's settings show), and only then is anything else it sends done. Until it has, nothing it sends
// is answered either: a datagram's source address is whatever its sender wrote there, so an answer to a stranger is one
// anybody can have sent to anybody else. The OSC settings here say what was refused instead. A sender let in is let go
// when it has been quiet for four days (its address may be another computer's by then); its next message is answered
// that the key is wanted again. Senders on this computer need no key.
// OSC over UDP has no more protection than this: the key crosses the network as it is, and on a network where others can
// send with a let-in computer's address, they can send as it. It is for a studio's own network.
#pragma once

#include <QHostAddress>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <map>
#include <vector>

#include "control/Osc.h"

class QAbstractSlider;
class QTimer;
class QUdpSocket;
class QWidget;

namespace montage {

class EditorState;
class LiveLink;
class MixerPanel;
class PlaybackController;

class OscControl : public QObject {
    Q_OBJECT
public:
    OscControl(EditorState* state, MixerPanel* mixer, PlaybackController* program, LiveLink* link, QWidget* window,
               QObject* parent = nullptr);
    ~OscControl() override;

    // Listens on `port` (0: any free one), on this computer only or on the network too; false with the error. On the
    // network it needs a key (setKey) and refuses to start without one.
    bool start(quint16 port, bool network, QString* error = nullptr);
    // The key senders on other computers send first (/montage/key <key>). Changing it lets go every sender let in.
    void setKey(const QString& key);
    QString key() const { return key_; }
    // A new key: 24 random bytes as base64url.
    static QString makeKey();
    void stop();
    bool isRunning() const;
    quint16 port() const;
    // Where feedback goes: this port at the address messages last came from (0: none; never the port it listens on).
    void setFeedbackPort(quint16 port);
    quint16 feedbackPort() const { return feedbackPort_; }
    // What the transport messages do that lives in the main window: "marker", "save", "record", "loop",
    // "previousEdit", "nextEdit".
    void setCommand(const QString& name, std::function<void()> fn) { commands_[name] = std::move(fn); }

    // Whether /montage/tool/ runs agent tools (off: refused).
    void setToolsAllowed(bool on) { toolsAllowed_ = on; }
    bool toolsAllowed() const { return toolsAllowed_; }
    // A message, as if it came from `from` (the socket's are handled so; public for tests). False with the reason
    // (also sent back as /montage/error) when it was not understood or could not be done.
    bool handle(const osc::Message& m, const QHostAddress& from = QHostAddress::LocalHost, QString* error = nullptr);
    // A menu command's address part ("Sequence/Add Marker" -> "sequence/add_marker"), and every command's full address
    // with its id, in menu order (for the settings dialog).
    static QString slug(const QString& commandId);
    // An IPv4 address as itself when it is given as an IPv6 one (::ffff:10.1.2.3): a socket that takes both kinds, as
    // this one is where the computer has IPv6, names its IPv4 senders so. Any other address as it is.
    static QHostAddress plainAddress(const QHostAddress& a);
    QList<std::pair<QString, QString>> commandAddresses() const;
    // The milliseconds that how long a sender was quiet is counted in (null: this computer's; tests give their own).
    void setClock(std::function<qint64()> ms) { clock_ = std::move(ms); }
    // This computer's: milliseconds that only go forward and count the time it slept (while a laptop is closed for a
    // weekend, addresses change hands all the same). Not the time of day, which can be set forward.
    static qint64 uptimeMs();

signals:
    // A sender on another computer not let in sent something: said at most once a second.
    void refused(const QString& from, const QString& why);
    void runningChanged(bool running);
    void handled(const QString& address, bool ok);

private:
    // Senders on other computers that sent the key (since started), and when they last sent anything.
    struct Admitted {
        QHostAddress from;
        qint64 heardMs = 0;
        bool lapsed = false;  // (quiet too long: the key again before anything else)
        qint64 toldMs = 0;    // when it was last told so
    };
    void readPending();
    void send(const osc::Message& m);
    void send(const osc::Message& m, const QHostAddress& to);
    void sendError(const QString& why, const QHostAddress& to);
    qint64 now() const;
    void letGo();  // those quiet too long
    Admitted* letIn(const QHostAddress& from);  // `from`'s entry while it is let in (null: not)
    void hold(QAbstractSlider* control);  // moved from here: held a second, so Touch and Latch passes write it
    void sendFeedback();  // what changed since last time (playing, timecode, loop)
    bool command(const QString& name, QString* error);
    bool runTool(const QString& name, const osc::Message& m, QString* error);
    bool adm(const osc::Message& m, QString* error);  // ADM-OSC (control/AdmOsc.h): an object's position, gain or mute

    EditorState* state_;
    MixerPanel* mixer_;
    PlaybackController* program_;
    LiveLink* link_;
    QWidget* window_;
    QUdpSocket* socket_ = nullptr;
    QTimer* feedbackTimer_ = nullptr;
    std::map<QString, std::function<void()>> commands_;
    QHostAddress peer_;  // where messages last came from
    quint16 feedbackPort_ = 0;
    bool toolsAllowed_ = false;
    QString key_;
    std::vector<Admitted> admitted_;
    std::function<qint64()> clock_;
    qint64 refusedMs_ = -1000000;             // when a refusal was last said
    qint64 errorsMs_ = 0;                     // the second `errors_` counts in
    int errors_ = 0;                          // errors sent to other computers in it
    std::map<QAbstractSlider*, qint64> heldUntil_;
    int playingSent_ = -1, loopSent_ = -1;
    QString timecodeSent_;
    int calls_ = 0;
};

}  // namespace montage
