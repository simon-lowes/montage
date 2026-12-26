// Montage — capture from a Blackmagic DeckLink or UltraStudio input (SDI and HDMI), through the Desktop Video driver's
// DeckLink API (render/DeckLinkOutput.cpp loads it: its library on Linux and macOS, its COM classes on Windows). The
// card's frames come as received ST 2110 frames do (st2110::Input::FrameSource), so Capture records, watches and
// labels them as it does an ST 2110 feed's: 10-bit (v210) or 8-bit 4:2:2 pictures, the embedded 48 kHz sound (2, 8 or
// 16 channels, 32-bit), and RP 188 time code. A mode is asked for by name ("1080i50"), or found from the signal where
// the card detects formats (the input started again in the mode and depth the signal has).
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "render/ReferenceOutput.h"
#include "render/St2110Receive.h"

namespace montage::output {

struct DeckLinkInputDevice {
    std::string id, name;     // id "<n>:<name>", as the output's
    std::vector<Mode> modes;  // the modes it takes in
    bool tenBit = false;      // takes v210
    bool detects = false;     // finds the signal's format by itself
    int audioChannels = 2;    // at most
};
// The cards with inputs (none, with `why`, when Desktop Video is not installed).
std::vector<DeckLinkInputDevice> deckLinkInputs(std::string* why = nullptr);
// Whether there is a card with an input, without asking any card for its modes.
bool anyDeckLinkInput();

struct DeckLinkInputOptions {
    std::string device;  // its id, its name, or its number ("" the first)
    std::string mode;    // a mode's name ("" or "auto": found from the signal, else the card's first)
    bool tenBit = true;  // v210 when the card takes it, else 8-bit
    int audioChannels = 2;  // 0 none
    int queue = 8;          // pictures held for the reader (older ones let go, and counted; their sound comes without them)
};
// Opens the input and starts it; null with `error` when it cannot.
std::unique_ptr<st2110::Input::FrameSource> openDeckLinkInput(const DeckLinkInputOptions& o, std::string* error = nullptr);

}  // namespace montage::output
