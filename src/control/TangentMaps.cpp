#include "TangentMaps.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

namespace montage::tangent {

namespace {

constexpr const char* kFormat = "montage-panel-map";

// Each mode's controls, most wanted first: a panel with fewer encoders or buttons takes the first of them.
const std::map<std::string, std::vector<std::string>>& encoderOrder() {
    static const std::map<std::string, std::vector<std::string>> order{
        {"primaries",
         {"color_correct.lift", "color_correct.gamma", "color_correct.gain", "color_correct.offset", "color_correct.exposure",
          "color_correct.contrast", "color_correct.pivot", "color_correct.saturation", "color_correct.temperature", "color_correct.tint",
          "color_correct.highlights", "color_correct.shadows"}},
        {"hdr",
         {"hdr_palette.zone.exposure", "hdr_palette.zone.saturation", "menu:hdr_zone", "hdr_palette.zone.range", "hdr_palette.zone.falloff",
          "hdr_palette.zone.r", "hdr_palette.zone.g", "hdr_palette.zone.b", "hdr_palette.exposure", "hdr_palette.saturation",
          "hdr_palette.contrast", "hdr_palette.pivot"}},
        {"curves",
         {"menu:curve_channel", "curves.point.2", "curves.point.4", "curves.point.0", "curves.point.1", "curves.point.3", "curves.mix"}},
        {"warper",
         {"menu:warper_spoke", "color_warper.hue", "color_warper.saturation", "menu:warper_ring", "color_warper.luma", "color_warper.mix"}},
    };
    return order;
}

std::vector<std::string> buttonOrder(const std::string& mode) {
    std::vector<std::string> b{"action:tangent:mode:primaries", "action:tangent:mode:hdr", "action:tangent:mode:curves",
                               "action:tangent:mode:warper", "action:tangent:previous_node", "action:tangent:next_node",
                               "action:tangent:play"};
    if (mode == "hdr") b.push_back("menu:hdr_zone");
    else if (mode == "curves") b.push_back("menu:curve_channel");
    else if (mode == "warper") b.push_back("menu:warper_ring");
    else b.push_back("action:tangent:next_mode");
    return b;
}

PanelMap made(const std::string& panel, size_t encoders, size_t buttons) {
    PanelMap m;
    m.panel = panel;
    for (const PanelMode& mode : panelModes()) {
        const std::vector<std::string>& e = encoderOrder().at(mode.key);
        m.encoders[mode.key].assign(e.begin(), e.begin() + std::min(encoders, e.size()));
        const std::vector<std::string> b = buttonOrder(mode.key);
        m.buttons[mode.key].assign(b.begin(), b.begin() + std::min(buttons, b.size()));
    }
    return m;
}

std::string at(const std::map<std::string, std::vector<std::string>>& list, const std::string& mode, uint32_t index) {
    const auto it = list.find(mode);
    return it == list.end() || index >= it->second.size() ? std::string() : it->second[index];
}

}  // namespace

const std::vector<PanelMode>& panelModes() {
    static const std::vector<PanelMode> modes{
        {"primaries", "Primaries"}, {"hdr", "HDR Palette"}, {"curves", "Curves"}, {"warper", "Colour Warper"}};
    return modes;
}

std::string PanelMap::encoder(const std::string& mode, uint32_t index) const { return at(encoders, mode, index); }

std::string PanelMap::button(const std::string& mode, uint32_t index) const { return at(buttons, mode, index); }

bool parsePanelMap(const std::string& json, PanelMap& out, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json), &pe);
    if (!doc.isObject()) return fail("Not JSON: " + pe.errorString().toStdString());
    const QJsonObject o = doc.object();
    if (o.value("format").toString() != QLatin1String(kFormat)) return fail("Not a Montage panel map");
    if (o.value("version").toInt() > 1) return fail("A panel map from a later Montage");
    PanelMap m;
    m.panel = o.value("panel").toString().toStdString();
    if (m.panel.empty()) return fail("The map names no panel");
    const QJsonObject modes = o.value("modes").toObject();
    for (const PanelMode& mode : panelModes()) {
        const QJsonObject mo = modes.value(QLatin1String(mode.key)).toObject();
        for (auto [name, list] : {std::pair{"encoders", &m.encoders}, std::pair{"buttons", &m.buttons}}) {
            std::vector<std::string>& controls = (*list)[mode.key];
            // (a panel has a few hundred controls at most)
            for (const QJsonValue& v : mo.value(QLatin1String(name)).toArray())
                if (controls.size() < 1024) controls.push_back(v.toString().toStdString());
        }
    }
    out = std::move(m);
    return true;
}

std::string panelMapJson(const PanelMap& map) {
    QJsonObject modes;
    for (const PanelMode& mode : panelModes()) {
        QJsonObject mo;
        for (auto [name, list] : {std::pair{"encoders", &map.encoders}, std::pair{"buttons", &map.buttons}}) {
            QJsonArray a;
            if (const auto it = list->find(mode.key); it != list->end())
                for (const std::string& c : it->second) a.append(QString::fromStdString(c));
            mo.insert(QLatin1String(name), a);
        }
        modes.insert(QLatin1String(mode.key), mo);
    }
    const QJsonObject o{{"format", kFormat}, {"version", 1}, {"panel", QString::fromStdString(map.panel)}, {"modes", modes}};
    return QJsonDocument(o).toJson().toStdString();
}

const std::vector<PanelMap>& defaultPanelMaps() {
    // (encoders and buttons as Montage numbers them on each panel; the Hub reports how many a panel has)
    static const std::vector<PanelMap> maps{made("Element-Tk", 3, 8),  made("Element-Mf", 3, 8), made("Element-Kb", 12, 8),
                                            made("Element-Bt", 0, 8),  made("Wave", 12, 8),       made("Ripple", 3, 4)};
    return maps;
}

const PanelMap* defaultPanelMap(const std::string& panel) {
    for (const PanelMap& m : defaultPanelMaps())
        if (m.panel == panel) return &m;
    return nullptr;
}

}  // namespace montage::tangent
