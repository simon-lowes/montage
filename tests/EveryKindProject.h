// Montage tests — a small project holding every kind of track and clip Montage has had since its first phase: colour,
// gradient, bars and title generators, a still from a file, a nested sequence, an adjustment layer, a switched-off clip
// and one played fast; effects with keyframes, blend modes and opacity, transitions between clips and a fade, sound
// from a file on two tracks with their own effects, a bus, markers (a range and a chapter), In and Out, a caption
// track, a colour group and a muted and a locked track. 192 x 108 at 25 fps, 100 frames, so its frames are quick to
// make. The undo test edits it at random; the old projects' fixtures (tests/data/projects/phase-*.montage) are it as
// each phase's Montage read and wrote it.
//
// `data` is the test data folder: the sound is its jfk.wav, the still faces/jfk-color.jpg. The title is set in
// Oswald (fonts/Oswald-wght.ttf), the same font on every computer once a test adds it.
#pragma once

#include <string>

#include "core/ColorGroups.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/Model.h"

namespace montage::testing {

inline Project everyKindProject(const std::string& data) {
    Project p;
    Sequence seq = makeSequence(p, "Every Kind", 192, 108, Rational{25, 1}, 6, 2);
    p.sequences.push_back(seq);
    p.activeSequence = seq.id;
    // The nested sequence: a colour matte, inverted.
    {
        Sequence inner = makeSequence(p, "Nested", 192, 108, Rational{25, 1}, 1, 1);
        Clip c = makeGeneratorClip(p, "color", 40);
        c.generator.params["color.r"] = 0.1;
        c.generator.params["color.g"] = 0.6;
        c.generator.params["color.b"] = 0.3;
        c.effects.push_back(makeEffect(p, "invert"));
        edit::overwrite(p, inner, {TrackKind::Video, 0}, c);
        MediaItem m;
        m.id = p.newId();
        m.kind = MediaKind::Sequence;
        m.name = inner.name;
        m.sequenceId = inner.id;
        m.hasVideo = m.hasAudio = true;
        m.width = 192;
        m.height = 108;
        m.fps = {25, 1};
        p.sequences.push_back(inner);
        p.media.push_back(m);
    }
    MediaItem sound;
    sound.id = p.newId();
    sound.kind = MediaKind::Audio;
    sound.name = "jfk.wav";
    sound.path = data + "/jfk.wav";
    sound.duration = 11;
    sound.hasAudio = true;
    sound.sampleRate = 16000;
    sound.channels = 1;
    sound.audioCodec = "pcm_s16le";
    p.media.push_back(sound);
    MediaItem still;
    still.id = p.newId();
    still.kind = MediaKind::Image;
    still.name = "jfk-color.jpg";
    still.path = data + "/faces/jfk-color.jpg";
    still.hasVideo = true;
    still.width = 320;
    still.height = 400;
    still.videoCodec = "mjpeg";
    p.media.push_back(still);
    const MediaItem nested = p.media.front();
    p.bins = {"Sounds", "Stills"};

    Sequence& s = *p.active();
    auto v = [](int i) { return TrackRef{TrackKind::Video, i}; };
    auto a = [](int i) { return TrackRef{TrackKind::Audio, i}; };
    // V1: red into a graded gradient through a cross dissolve, a dip to black at the end.
    Clip red = makeGeneratorClip(p, "color", 50);
    red.name = "Red";
    red.generator.params["color.r"] = 0.85;
    red.generator.params["color.g"] = 0.15;
    red.generator.params["color.b"] = 0.1;
    edit::overwrite(p, s, v(0), red);
    Clip grad = makeGeneratorClip(p, "gradient", 50);
    grad.name = "Gradient";
    grad.start = 50;
    Effect cc = makeEffect(p, "color_correct");
    cc.params["saturation"] = 1.3;
    grad.effects.push_back(cc);
    Effect vig = makeEffect(p, "vignette");
    vig.params["amount"].addKey(0, 0);
    vig.params["amount"].addKey(49, 80, Interp::Smooth);
    grad.effects.push_back(vig);
    edit::overwrite(p, s, v(0), grad);
    edit::addTransition(p, s, red.id, edit::Edge::Out, "cross_dissolve", 10);
    edit::addTransition(p, s, grad.id, edit::Edge::Out, "dip_to_black", 8);
    // V2: bars, smaller and moving, screened at 70 %, with a mosaic; a switched-off colour after it.
    Clip bars = makeGeneratorClip(p, "bars", 60);
    bars.name = "Bars";
    bars.start = 10;
    bars.motion.params["scale"].addKey(0, 40);
    bars.motion.params["scale"].addKey(59, 60);
    bars.motion.params["pos_x"].addKey(0, -30);
    bars.motion.params["pos_x"].addKey(59, 30, Interp::Hold);
    bars.motion.params["opacity"] = 70;
    bars.blendMode = "screen";
    Effect mosaic = makeEffect(p, "mosaic");
    bars.effects.push_back(mosaic);
    edit::overwrite(p, s, v(1), bars);
    Clip off = makeGeneratorClip(p, "color", 20);
    off.name = "Switched Off";
    off.start = 75;
    off.enabled = false;
    edit::overwrite(p, s, v(1), off);
    // V3: a title, blurred as it comes in.
    Clip title = makeGeneratorClip(p, "title", 70);
    title.name = "Title";
    title.start = 20;
    title.generator.strings["text"] = "Montage";
    title.generator.strings["font"] = "Oswald";
    title.generator.params["size"] = 30;
    title.generator.params["shadow"] = 2;
    Effect blur = makeEffect(p, "gaussian_blur");
    blur.params["radius"].addKey(0, 8);
    blur.params["radius"].addKey(15, 0);
    title.effects.push_back(blur);
    edit::overwrite(p, s, v(2), title);
    // V4: the still, small in a corner, played twice as fast, with a drop shadow.
    Clip face = makeClip(p, still, TrackKind::Video, s);
    face.start = 30;
    face.duration = 40;
    face.motion.params["scale"] = 25;
    face.motion.params["pos_x"] = 60;
    face.motion.params["pos_y"] = -20;
    face.effects.push_back(makeEffect(p, "drop_shadow"));
    edit::overwrite(p, s, v(3), face);
    edit::setSpeed(p, *p.active(), face.id, 2.0, false);
    // V5: the nested sequence, faded in.
    Clip nest = makeClip(p, nested, TrackKind::Video, s);
    nest.start = 60;
    nest.duration = 40;
    nest.motion.params["opacity"].addKey(0, 0);
    nest.motion.params["opacity"].addKey(10, 50);
    edit::overwrite(p, s, v(4), nest);
    // V6: an adjustment layer over all of it.
    Clip adjust = makeGeneratorClip(p, "adjustment", 100);
    adjust.name = "Adjustment";
    Effect hue = makeEffect(p, "hue_sat");
    hue.params["hue"] = 20;
    adjust.effects.push_back(hue);
    edit::overwrite(p, s, v(5), adjust);
    // Sound: the speech on A1 with keyed volume and a 3-band EQ, again on A2 compressed; A2 goes through a bus.
    Clip speech = makeClip(p, sound, TrackKind::Audio, s);
    speech.duration = 100;
    speech.audio.params["gain_db"].addKey(0, -6);
    speech.audio.params["gain_db"].addKey(90, 0);
    speech.effects.push_back(makeEffect(p, "eq3"));
    edit::overwrite(p, s, a(0), speech);
    Clip again = makeClip(p, sound, TrackKind::Audio, s);
    again.start = 50;
    again.duration = 50;
    again.sourceIn = 50;
    again.effects.push_back(makeEffect(p, "compressor"));
    edit::overwrite(p, s, a(1), again);
    edit::addTransition(p, s, again.id, edit::Edge::In, "crossfade", 10);
    Sequence& sq = *p.active();
    Bus bus;
    bus.id = p.newId();
    bus.name = "Dialogue Bus";
    bus.effects.push_back(makeEffect(p, "limiter"));
    sq.buses.push_back(bus);
    sq.audioTracks[1].output = bus.id;
    sq.audioTracks[1].volumeDb = -3;
    sq.audioTracks[1].pan = -0.25;
    sq.masterEffects.push_back(makeEffect(p, "highpass"));
    // Tracks: named, one muted, one locked.
    sq.videoTracks[2].name = "Titles";
    sq.videoTracks[4].muted = false;
    sq.videoTracks[5].locked = true;
    sq.audioTracks[0].name = "Speech";
    // Marks, markers and captions.
    sq.inPoint = 5;
    sq.outPoint = 94;
    Marker m1;
    m1.t = 12;
    m1.name = "Look here";
    m1.comment = "A note";
    m1.color = 2;
    sq.markers.push_back(m1);
    Marker m2;
    m2.t = 50;
    m2.duration = 20;
    m2.name = "Part two";
    m2.chapter = true;
    sq.markers.push_back(m2);
    CaptionTrack ct;
    ct.id = p.newId();
    ct.captions.push_back({10, 40, "Ask not", {}});
    ct.captions.push_back({45, 80, "what your country\ncan do for you", {}});
    sq.captionTracks.push_back(ct);
    // A colour group holding the gradient.
    edit::makeColorGroup(p, sq, {grad.id}, "Warm");
    return p;
}

}  // namespace montage::testing
