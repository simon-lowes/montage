// Montage — Tangent's colour panels (Elements, Ripple, Wave 2, Arc) through Tangent Hub (control/Tangent.h), as
// Resolve and Lumetri use them. While on, Montage looks for the Hub on this computer (again every few seconds while it
// is not there), names itself and writes the controls it offers (controls.xml, in Montage's data folder) for Tangent
// Mapper and the panels' own default maps:
//
//   Primaries   every Color Correct control (Lift, Gamma and Gain, each master and red, green and blue, bound together
//               for the trackballs; Offset, Exposure, Contrast and Pivot, Saturation, Temperature and Tint, the tone
//               controls and Vibrance). A turn changes the graded clip's Color Correct at the playhead (the one in its
//               picked node, a shared node's in the shared node, added there if it has none), its keyframe there if it
//               has keyframes; a run of turns on one node is one undo step. Reset puts the control back to its default.
//   HDR Palette every HDR Palette control, and its zone's (the zone picked on a menu) for the panels' maps.
//   Curves      five points of the Curves channel picked on a menu (inputs 0, 1/4, 1/2, 3/4 and 1) and its mix.
//   Colour Warper  the hue, saturation and brightness moves of the mesh point picked on the spoke and ring menus.
//   Node        a menu: the graded clip's correctors in turn (the Nodes panel follows).
//   Transport   the jog wheel steps a frame a count, the shuttle ring plays at 1, 2, 4... 32 times either way as it turns
//               further, and stops back in the middle.
//   Commands    every menu command (as Keyboard Shortcuts lists it), plus Play / Stop and the next and previous node.
//
// Modes: Primaries, HDR Palette, Curves and Colour Warper, chosen from the panel (the Hub's mode change, or the Next
// Mode and mode commands); the Hub's maps (Tangent Mapper's) can give each mode its own controls. Panels the Hub hands
// over unmanaged are mapped by Montage itself (control/TangentMaps.h): its default map for each panel type, or the
// user's in the maps folder beside controls.xml (the defaults are written to maps/defaults to start from), each mode
// its own; their displays show the mode and what each encoder drives.
//
// The graded clip is the one the Inspector shows (its node the one picked in the Nodes panel), else the top picture
// clip at the playhead.
// The panels' displays show its name and node. When the clip, node or its values change elsewhere, the Hub is told to
// ask for every value again.
#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <map>
#include <memory>

#include "control/Tangent.h"
#include "control/TangentMaps.h"
#include "core/Model.h"

class QTcpSocket;
class QTimer;
class QWidget;

namespace montage {

class EditorState;
class PlaybackController;

class TangentControl : public QObject {
    Q_OBJECT
public:
    struct Hooks {
        std::function<PlaybackController*()> controller;  // the monitor the transport drives
    };
    TangentControl(EditorState* state, QWidget* window, Hooks hooks, QObject* parent = nullptr);
    ~TangentControl() override;

    // Connects to the Hub now and while on (and lets it go when turned off).
    void setEnabled(bool on);
    bool isEnabled() const { return enabled_; }
    bool isConnected() const;  // (and the Hub has greeted it)
    QString lastError() const { return error_; }
    // The Hub's port (tests run their own) and the folder controls.xml goes in.
    void setPort(quint16 port) { port_ = port; }
    void setFolder(const QString& dir) { folder_ = dir; }
    QString folder() const;

    // Ids: a control's (a Color Correct control by its own name, "lift_r", as before; others as "effect.control":
    // "hdr_palette.dark_r", "hdr_palette.zone.exposure", "curves.point.2", "color_warper.hue"), the menus', the
    // modes', a command's (a menu command's id, or one of "tangent:play", "tangent:next_node", "tangent:previous_node",
    // "tangent:next_mode", "tangent:previous_mode", "tangent:mode:<key>").
    static uint32_t parameterId(const std::string& name);
    static constexpr uint32_t kNodeMenu = 0x04000001;
    static constexpr uint32_t kZoneMenu = 0x04000002;
    static constexpr uint32_t kChannelMenu = 0x04000003;
    static constexpr uint32_t kSpokeMenu = 0x04000004;
    static constexpr uint32_t kRingMenu = 0x04000005;
    static constexpr uint32_t kMode = 0x00010001;  // Primaries; the others follow (kMode + 1...), as panelModes() lists them
    static uint32_t modeId(const std::string& key);
    QString mode() const;  // its key
    void setMode(const QString& key);  // (the Hub told)
    // The menus' picks: the HDR Palette zone, the Curves channel (master, red, green, blue), the Warper point.
    int zone() const { return zone_; }
    int curveChannel() const { return channel_; }
    int warpSpoke() const { return spoke_; }
    int warpRing() const { return ring_; }
    // A panel map's targets (TangentMaps.h) by name, with their ids, as offered.
    std::vector<std::string> parameterNames() const;
    uint32_t actionId(const QString& command) const;
    // The command an action id from the Hub reaches (empty if none): a control mapped before a command's menu text
    // changed sends the id its former name hashed to, and still reaches it.
    QString actionCommand(uint32_t id) const;
    // What it offers, as controls.xml says it.
    tangent::ControlSystem controls() const;
    // The graded clip, its node, and the frame within it (0 clip: none).
    struct Target {
        Id clip = 0;
        int node = 0;
        FrameTime at = 0;
    };
    Target target() const;
    // A control's value there (its default with none): a Color Correct control by its name, others as
    // "effect.control" (as parameterId names them).
    double value(const std::string& name) const;
    // Sets a control on the graded clip (its effect made when it has none), as a turn of the panel does, the undo step
    // named `label` (a run of changes on the node is one step).
    bool set(const std::string& name, double to, const QString& label) { return change(name, to, false, label); }

    // A message from the Hub, as if it came over the connection (they are handled so; public for tests).
    void handle(const tangent::HubMessage& m);
    // The map Montage uses for an unmanaged panel type (the user's, else its default; null for a type it has none
    // for), read when the Hub greets it.
    const tangent::PanelMap* panelMap(const std::string& panel) const;
    // The user's map files that were not used, and why ("broken.json: Not a Montage panel map").
    QStringList mapProblems() const { return mapProblems_; }

signals:
    void connectionChanged();

private:
    void tryConnect();
    void readHub();
    void lost();
    void send(const std::string& bytes);
    void introduce();  // controls.xml written, Montage named
    struct Param;
    const Param* param(const std::string& name) const;
    bool change(const std::string& name, double to, bool reset, const QString& label = QString());
    void sendValue(uint32_t id);
    void sendMenu(uint32_t id = kNodeMenu);
    void sendDisplay(const Target& t);
    double value(const std::string& name, const Target& t) const;
    double value(const Param& p, const Target& t) const;
    void buildParameters();
    // (`wrap`: past either end to the other, as a panel's button stepping a menu one way does)
    void stepMenu(uint32_t menu, int steps, bool reset = false, bool wrap = false);
    void switchMode(uint32_t id, bool tellHub);
    void loadMaps();
    void unmanaged(const tangent::HubMessage& m);
    void writePanelDisplays(uint32_t panel);
    QString targetName(const std::string& target) const;
    void watch();  // the clip, node and values: the Hub told when they change
    void command(const QString& id, bool on);
    void buildActions();

    EditorState* state_;
    QWidget* window_;
    Hooks hooks_;
    QTcpSocket* socket_ = nullptr;
    QTimer* retry_ = nullptr;
    QTimer* watch_ = nullptr;
    tangent::Decoder decoder_;
    bool enabled_ = false, introduced_ = false;
    quint16 port_ = tangent::kHubPort;
    QString folder_, error_;
    std::map<uint32_t, std::string> parameters_;  // id -> its name (parameterId's)
    std::map<std::string, std::shared_ptr<const Param>> params_;  // by name
    uint32_t mode_ = kMode;
    int zone_ = 0, channel_ = 0, spoke_ = 0, ring_ = 4;
    std::map<std::string, tangent::PanelMap> maps_;  // by panel type
    QStringList mapProblems_;
    struct Panel {
        std::string type;
        uint32_t buttons = 0, encoders = 0, displays = 0, lines = 0, chars = 0;
        bool known = false;  // its capabilities heard
    };
    std::map<uint32_t, Panel> panels_;  // by the Hub's panel id
    std::map<uint32_t, QString> actions_;         // id -> command
    std::map<QString, uint32_t> actionIds_;
    QString watched_, displayed_;
    int shuttle_ = 0;  // the shuttle ring's place (its turns added up)
};

}  // namespace montage
