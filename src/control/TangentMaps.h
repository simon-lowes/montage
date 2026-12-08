// Montage — its own maps for colour panels driven as unmanaged panels (control/Tangent.h): for each panel type and
// each of Montage's panel modes, what each encoder and button does. Montage ships a default map for each panel type it
// knows; a map of the user's own (the same JSON, in the panels' folder) takes the place of the default for its panel.
//
// A map is JSON of Montage's own:
//
//   {"format": "montage-panel-map", "version": 1, "panel": "Element-Kb",
//    "modes": {"primaries": {"encoders": ["color_correct.lift", ...], "buttons": ["action:tangent:next_mode", ...]},
//              "hdr": {...}, "curves": {...}, "warper": {...}}}
//
// Encoders and buttons are listed in the order the Hub numbers them (from 0); "" leaves one unassigned. What each does:
//   <effect>.<control>          a number control of a colour effect (color_correct, hdr_palette, curves, color_warper):
//                               a turn moves it by its step per increment, a press puts it back to its default
//   hdr_palette.zone.<control>  the HDR Palette zone picked on the zone menu (exposure, saturation, r, g, b, range,
//                               falloff)
//   curves.point.<0-4>          the Curves channel picked on the channel menu, at input 0, 1/4, 1/2, 3/4 and 1
//   color_warper.<hue|saturation|luma>  the Colour Warper point picked on the spoke and ring menus
//   menu:<node|hdr_zone|curve_channel|warper_spoke|warper_ring>  a turn or press steps the menu
//   action:<command>            a command ("tangent:next_mode", "tangent:mode:hdr", "tangent:play", or a menu command
//                               by its Keyboard Shortcuts id): a press runs it
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace montage::tangent {

// Montage's panel modes, in order: their keys and names.
struct PanelMode {
    const char* key;
    const char* name;
};
const std::vector<PanelMode>& panelModes();  // primaries, hdr, curves, warper

struct PanelMap {
    std::string panel;  // the panel type (panelTypeName)
    std::map<std::string, std::vector<std::string>> encoders, buttons;  // by mode key
    // What a control does in a mode ("" when nothing).
    std::string encoder(const std::string& mode, uint32_t index) const;
    std::string button(const std::string& mode, uint32_t index) const;
};

// False (with the reason) for JSON that is not a panel map; modes Montage does not have are left out.
bool parsePanelMap(const std::string& json, PanelMap& out, std::string* error = nullptr);
std::string panelMapJson(const PanelMap& map);
// The maps Montage ships, one a panel type (Element-Tk, -Mf, -Kb, -Bt, Wave and Ripple).
const std::vector<PanelMap>& defaultPanelMaps();
const PanelMap* defaultPanelMap(const std::string& panel);

}  // namespace montage::tangent
