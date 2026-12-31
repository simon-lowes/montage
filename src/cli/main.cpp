// montage-cli — headless rendering, probing and project assembly.
#include <clocale>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QGuiApplication>
#include <QImage>
#include <QSettings>
#include <QTimer>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <QRegularExpression>
#include <mutex>
#include <thread>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/History.h"
#include "core/Interchange.h"
#include "core/ProjectCompat.h"
#include "core/ProjectIO.h"
#include "core/ProjectMerge.h"
#include "core/Provenance.h"
#include "core/Transcript.h"
#include "core/WideRegisters.h"
#include "media/LtcTimecode.h"
#include "media/SpeechSearch.h"
#include "media/TextReader.h"
#include "media/Analysis.h"
#include "render/AafExport.h"
#include "media/Decoder.h"
#include "media/Loudness.h"
#include "render/Nmos.h"
#include "media/JpegXs.h"
#include "render/St2110.h"
#include "render/St2110Receive.h"
#include "render/VideoPacking.h"
#include "automation/McpServer.h"
#include "automation/PythonHost.h"
#include "automation/ScriptHost.h"
#include "automation/ScriptPanel.h"
#include "media/Inference.h"
#include "media/Proxy.h"
#include "media/Recover.h"
#ifdef MONTAGE_LIVE_BRIDGE
#include "app/LiveBridge.h"
#endif
#include "media/Diarizer.h"
#include "media/Segmenter.h"
#include "media/BandwidthExtension.h"
#include "media/SpeechEnhance.h"
#include "media/MediaPool.h"
#include "media/MotionDeblur.h"
#include "media/SuperScale.h"
#include "media/Translator.h"
#include "media/InterfaceDrafts.h"
#include "media/VisualSearch.h"
#include "media/SoundSearch.h"
#include "media/DescribePicture.h"
#include "media/LanguageModel.h"
#include "media/StemSeparation.h"
#include "media/BanditSeparation.h"
#include "media/FaceMesh.h"
#include "media/Faces.h"
#include "media/DepthMap.h"
#include "media/VideoDepth.h"
#include "media/Rife.h"
#include "media/Matting.h"
#include "media/TextToSpeech.h"
#include "media/ContentCredentials.h"
#include "media/VoiceClone.h"
#include "media/Inpaint.h"
#ifdef MONTAGE_WITH_WHISPER
#include "media/Transcriber.h"
#endif
#include "render/ColorSpace.h"
#include "render/Compositor.h"
#include "render/GpuCompositor.h"
#include "render/EncodeFolders.h"
#include "render/Exporter.h"
#include "render/RenderFarm.h"
#include "render/FarmServer.h"
#include "render/FarmService.h"
#include "render/FarmStore.h"
#include "media/HwAccel.h"
#include "render/SegmentedExport.h"
#include "render/PerfBudget.h"
#include "render/SelfTest.h"

using namespace montage;

namespace {

std::atomic<bool> gCancel{false};

int usage() {
    std::fprintf(stderr,
                 "Montage %s — command line\n\n"
                 "Usage:  (with any command, --from-newer: go on with a project a newer version of Montage saved,\n"
                 "         without what this one does not know of it; else it is refused)\n"
                 "  montage-cli probe <media>\n"
                 "  montage-cli new -o <project.montage> [--size WxH] [--fps N[/D]] [--color-space ID]\n"
                 "                     [--hdr-peak NITS] <media>...\n"
                 "  montage-cli info <project.montage>\n"
                 "  montage-cli merge [base.montage] <mine.montage> <theirs.montage> -o <out.montage> [--take mine|theirs]\n"
                 "                     (two copies merged from the version both started from, recorded in a copy when\n"
                 "                     not given; conflicts take mine, or theirs, and their overlapping clips a new track)\n"
                 "  montage-cli render <project.montage> -o <output> [--preset NAME] [--in TC] [--out TC]\n"
                 "                     [--width W] [--height H] [--crf N] [--vcodec C] [--acodec C] [--proxies] [--gpu]\n"
                 "                     [--bitrate BITS_PER_SECOND [--two-pass]]  (two passes: H.264 and H.265)\n"
                 "                     [--hrd cbr|vbr [--vbv-maxrate BITS_PER_SECOND] [--vbv-buffer BITS]]  (H.264 and\n"
                 "                     H.265: the buffer model stated in the stream; the file is checked against it)\n"
                 "                     [--loudness LUFS [--ceiling dBTP] [--dialogue-gated]]  (e.g. --loudness -14: normalise the mix;\n"
                 "                     --loudness -27 --ceiling -2 --dialogue-gated: by its dialogue, as Netflix asks)\n"
                 "                     [--burn-captions [--caption-animation none|word|highlight|pop|one-word]]\n"
                 "                     [--embed-captions] [--color-space ID]\n"
                 "                     [--downmix-stereo] [--stems tracks|buses|roles]  (surround fold-down; WAV stems beside it)\n"
                 "                     [--burn-timecode] [--burn-clip-name] [--burn-text TEXT] [--burn-corner 0-5]\n"
                 "                     [--watermark IMAGE [--watermark-corner 0-5] [--watermark-opacity 0..1]]\n"
                 "                     (corners: 0 top left, 1 top centre, 2 top right, 3-5 bottom)\n"
                 "  montage-cli encode-folder <folder> --preset NAME -o <output folder> [--settle SECONDS] [--once]\n"
                 "      (each file that lands in the folder encoded once it stops growing, once each)\n"
                 "  montage-cli farm <farm> submit <project.montage> -o <output> [--name NAME] [--segments N] [--memory GB]\n"
                 "                     [--needs-gpu] [--notify URL]... [render's options]\n"
                 "                     (--segments: split at cuts into N parts that several nodes render, then one joins;\n"
                 "                      --memory: what the job needs, else estimated; --notify: told when it ends or stalls)\n"
                 "  montage-cli farm <farm> jobs|nodes [--json]\n"
                 "  montage-cli farm <farm> cancel|retry|remove <job>\n"
                 "  montage-cli farm <farm> notify [--add URL]... [--remove URL]... [--clear] [--stall-minutes N]\n"
                 "                     (a render farm: a folder every computer reaches, or montage-farm://KEY@host[:port], a farm\n"
                 "                      server's job database; jobs wait there for render nodes. notify: web addresses told by\n"
                 "                      HTTP POST when a job is done, fails or stalls)\n"
                 "  montage-cli node <farm> [--name NAME] [--map FROM=TO]... [--once] [--poll SECONDS] [--certificates FOLDER]\n"
                 "                     [--codecs LIST] [--memory GB] [--gpu yes|no] [--output-folder FOLDER]... [--key-file FILE]\n"
                 "                     [--install-service [--system [--service-user NAME]] | --remove-service [--system] | --print-service]\n"
                 "                     (a render node: renders the farm's waiting jobs one at a time, FROM paths read as TO;\n"
                 "                      Ctrl+C gives its job back for another node; --certificates: the DCP signing chain it\n"
                 "                      joins encrypted DCPs with, never on the farm's share; --codecs, --memory, --gpu no: only\n"
                 "                      jobs coded with those encoders (or kinds: h264, hevc, prores, dnxhr, av1, jpeg2000),\n"
                 "                      needing at most that much memory, not drawn on the GPU (and hardware encoders unused);\n"
                 "                      --output-folder: the only folders its jobs may write in (a service names at least one);\n"
                 "                      --key-file: a farm server's key read from a file, not the address (also for farm);\n"
                 "                      --install-service: started with the computer (--system, as the user installing it or\n"
                 "                      --service-user, never root) or your session, and again whenever it stops: systemd,\n"
                 "                      launchd or a Windows service, which runs as its own account)\n"
                 "  montage-cli farm-server --database FILE [--key-file FILE | --open] [--address ADDR] [--port N] [--no-watch]\n"
                 "                     [--install-service [--system] | --remove-service [--system] | --print-service]\n"
                 "                     (the farm's shared job database on this computer, for controllers and nodes on the local\n"
                 "                      network; prints the farm's address with its key, made beside the database; --open\n"
                 "                      asks no key, and only with --address, the trusted network's address of this computer)\n"
                 "  montage-cli st2110 [--mode 1080p25] [--depth 10|8] [--video ADDR:PORT] [--audio ADDR:PORT] [--data ADDR:PORT]\n"
                 "                     [--interface ADDR] [--ttl N] [--channels 2|8] [--seconds N] [--no-nmos] [--nmos-port N]\n"
                 "                     [--label NAME] [--registry URL | --domain DOMAIN [--dns-server ADDR]] [--allow-controller URL]\n"
                 "                     [--video2 ADDR:PORT --audio2 ADDR:PORT --data2 ADDR:PORT [--send-interface2 ADDR]]\n"
                 "                     [--receivers [--interface2 ADDR]] [--jpeg-xs BITS [--slices]] [--metadata ADDR:PORT [--metadata2 ADDR:PORT]]\n"
                 "                     [--aes3]\n"
                 "                     (colour bars and a tone sent as SMPTE ST 2110 video, sound and time code, their SDP files\n"
                 "                      printed; an NMOS node registers them and lets a controller route them (one shown in a web\n"
                 "                      browser from the local network, or from the address --allow-controller gives, which may\n"
                 "                      be given again for each); with --receivers\n"
                 "                      it offers receivers too, and says what a controller connects them to brings; the\n"
                 "                      second path's addresses send every packet twice, as ST 2022-7 does; --jpeg-xs: the\n"
                 "                      bars coded as JPEG XS at BITS a pixel (ST 2110-22, a slice a packet unit with --slices);\n"
                 "                      --metadata: each frame's number and time code as ST 2110-41 fast metadata;\n"
                 "                      --aes3: the tone as AES3 subframes, ST 2110-31)\n"
                 "  montage-cli frame <project.montage> --at TC -o <image.png|.jpg|.tif|.avif|.heic> [--rendition master|<trim target>] [--gain-map]\n"
                 "  montage-cli presets\n"
                 "  montage-cli colorspaces\n"
                 "  montage-cli devices                                (where AI models can run: CPU, GPU, NPU)\n"
                 "  montage-cli scenes <video> [--sensitivity 0..1]\n"
                 "  montage-cli proxy <video> -o <proxy.mp4|.mov> [--format h264|prores_proxy|dnxhr_lb|hevc10|apv]\n"
                 "                    [--width 960|half|quarter] [--sound]   (an editing proxy; ProRes and HEVC keep HDR)\n"
                 "  montage-cli upscale <video|image> -o <output> [--factor 2|3|4] [--strength 0..1]  (Super Scale)\n"
                 "  montage-cli loudness <media>\n"
                 "  montage-cli edl <project.montage> [-o out.edl]\n"
                 "  montage-cli otio <project.montage> [-o out.otio]\n"
                 "  montage-cli aaf <project.montage> -o <out.aaf> [--no-picture] [--bake-automation]   (Pro Tools, Fairlight, Media\n"
                 "      Composer: audio as WAVs in \"<out> Media\", video tracks linked to the original files; --bake-automation\n"
                 "      plays each track's volume and its automation into its clips' gain)\n"
                 "      [--avid-media [--drive DIR] [--codec dnxhr_sq] [--handles 30] [--bake]]   (for Media Composer: the media as\n"
                 "      MXF OP-Atom in DIR's \"Avid MediaFiles/MXF/<n>\", the AAF linked to it)\n"
                 "  montage-cli xml <project.montage> [-o out.xml]       (Final Cut Pro 7 XML)\n"
                 "  montage-cli fcpxml <project.montage> [-o out.fcpxml] [--version 1.15|1.10]\n"
                 "  montage-cli import <timeline.xml|.fcpxml|.otio|.edl> -o <project.montage> [--fps N]\n"
                 "  montage-cli bench <project.montage> [--scale 0.5] [--frames 120] [--gpu]\n"
                 "  montage-cli selftest [-o report.txt] [--size 3840x2160] [--fps 25] [--seconds 3] [--codecs h264,hevc10,prores,dnxhr,av1]\n"
                 "                     [--gpu] [--no-playback] [--no-audio] [--audio-host ID] [--audio-device ID] [--buffer N]\n"
                 "                     [--click [--loop OUT:IN]] [--no-controls] [--deck PORT]... [--tangent-port N]   (the hardware\n"
                 "                     self-test: 4K playback for each codec, the audio round trip and control surfaces, written to one\n"
                 "                     report to attach to an issue; --click sends a click out of output OUT (1) to measure the round\n"
                 "                     trip where a cable brings it back on input IN (1))\n"
                 "  montage-cli budget record|check|show [--file budgets.json] [--size 3840x2160] [--fps 25] [--frames 12]\n"
                 "                     [--source h264|hevc10|prores|dnxhr|av1] [--output h264|prores|hevc10] [--gpu] [--margin 25]\n"
                 "                     [--repeats 3] [--no-playback] [--no-render] [--sound] [--folder DIR]   (4K real-time budgets: record\n"
                 "                     measures the 4K workload's playback and render by stage and files it as this computer's budget;\n"
                 "                     check measures again and exits 1 when the frame or a stage is slower than the budget by more\n"
                 "                     than the margin (%%), naming the stage; 2 when there is no budget to check against)\n"
                 "  montage-cli transcribe <media> [--model base.en|PATH] [--language auto|en|...] [--translate] [--speakers [N]]\n"
                 "                     [--srt out.srt] [--vtt out.vtt] [--json out.json] [--txt out.txt]\n"
                 "  montage-cli models\n"
                 "  montage-cli shots <project.montage> \"a red car at night\" [--max N]   (find shots by description)\n"
                 "  montage-cli sounds <project.montage> \"applause\" [--max N]   (find sounds by description)\n"
                 "  montage-cli people <project.montage> [--person NAME|ID]   (who is in the footage, and where)\n"
                 "  montage-cli repair <file> [--reference good.mov] [-o out] [--overwrite]   (an interrupted recording: an MP4 or MOV without its\n"
                 "              index, rebuilt from a good clip from the same camera; an MXF without its footer; a WAV with wrong sizes)\n"
                 "  montage-cli ltc <file> [--seconds 30]   (the LTC timecode recorded on a sound channel)\n"
                 "  montage-cli ltc -o ltc.wav --start 01:00:00:00 --duration S [--fps 25] [--non-drop] [--rate 48000]   (write LTC)\n"
                 "  montage-cli stems <file> [--stems 2|3|4|5|speakers] [--language eng|multi|deu|fra|spa|cmn|fao] [--from S] [--to S] [-o folder]\n"
                 "                     (vocals, drums..., dialogue, music and effects, or two voices, as WAVs)\n"
                 "  montage-cli speak \"text\" -o voice.wav [--voice af_heart] [--speed 1]   (a voiceover from text; --phonemes prints them)\n"
                 "  montage-cli clone-speech \"text\" --voice sample.wav -o out.wav --consent [--language en] [--from S] [--to S]\n"
                 "              [--speed 1] [--exaggeration 0.5]   (in the voice of the sample, with its owner's consent; 23 languages)\n"
                 "  montage-cli credentials <file> [--json]   (its Content Credentials: who signed it, intact or not, AI use)\n"
                 "  montage-cli sign <file> --cert chain.pem --key key.pem [--project <project.montage>] [--allow-ai-training]\n"
                 "              (Content Credentials: made in Montage, with the project's AI use and its sources' credentials)\n"
                 "  montage-cli convert-voice <speech> --voice sample.wav -o out.wav --consent [--from S] [--to S]\n"
                 "              [--voice-from S] [--voice-to S]   (the speech said again in the sample's voice, as long as it was)\n"
                 "  montage-cli script [--project <project.montage>] [--press <button> [--set id=value]...] [--install-packages] <file.lua|.py> [arg...]\n"
                 "                                       (a Lua or Python script driving Montage's tools; montage.add_title{text =\n"
                 "                                        \"Hi\"} (Python: montage.add_title(text=\"Hi\")) calls montage_add_title.\n"
                 "                                        Python is the computer's ($MONTAGE_PYTHON, else python3; 3.8 or later),\n"
                 "                                        else Montage's own. Packages a Python script names (# /// script)\n"
                 "                                        go into its own environment with --install-packages.\n"
                 "                                        A script with a panel prints it, or with\n"
                 "                                        --press runs as if that button were pressed, --set filling its controls)\n"
                 "  montage-cli mcp [--live]              (Model Context Protocol server on stdio, for AI agents;\n"
                 "                                        --live: on the project open in Montage, with Tools > Agent Link on)\n"
                 "  montage-cli captions <project.montage> [-o out.srt|.vtt|.scc|.mcc|.ttml|.stl|.ass] [--transcribe MODEL]\n"
                 "                     [--generate] [--import file.srt|.vtt|.scc|.mcc|.ttml|.stl|.ass] [--save]\n"
                 "  montage-cli translate <subtitles.srt|.vtt> --to LANG [--from LANG] [-o out.srt|out.vtt]\n"
                 "                     (on this computer, with Opus-MT; LANG is de, fr, es, ja... see `models`)\n"
                 "  montage-cli draft-interface <translations/montage_LANG.ts> [--to LANG] [--limit N] [-o out.ts]\n"
                 "                     (first drafts of Montage's own interface, for a translator to check in Qt Linguist)\n"
                 "  montage-cli apply-main-words <translations/main-words.csv> <translations/montage_LANG.ts>... [--check]\n"
                 "                     (the table's words for menus, panels and tools put into the translations, before\n"
                 "                      draft-interface fills the rest; --check only says what differs, and fails)\n"
                 "  montage-cli check-interface <translations/montage_LANG.ts>... [--fix]\n"
                 "                     (Qt Linguist's checks of each translated text; --fix puts the drafts right where it can)\n"
                 "  montage-cli interface-review <translations/montage_LANG.ts> [--all] [-o sheet.csv]\n"
                 "  montage-cli apply-interface-review <translations/montage_LANG.ts> <sheet.csv> [-o out.ts]\n"
                 "                     (a review sheet for a speaker of the language, and their corrections, approvals and\n"
                 "                      notes applied back: see translations/README.md)\n"
                 "  montage-cli interface-texts [-o src/app/EngineTexts.cpp]\n"
                 "                     (the engine's texts the interface shows, listed for lupdate to translate)\n",
                 MONTAGE_VERSION);
    return 2;
}

bool parseFps(const std::string& s, Rational& out) {
    auto slash = s.find('/');
    try {
        if (slash == std::string::npos) {
            double v = std::stod(s);
            if (std::fabs(v - 29.97) < 0.01) out = {30000, 1001};
            else if (std::fabs(v - 23.976) < 0.01) out = {24000, 1001};
            else if (std::fabs(v - 59.94) < 0.01) out = {60000, 1001};
            else out = {int(std::lround(v)), 1};
        } else {
            out = {std::stoi(s.substr(0, slash)), std::stoi(s.substr(slash + 1))};
        }
    } catch (...) {
        return false;
    }
    return out.valid();
}

std::string kindName(MediaKind k) {
    switch (k) {
        case MediaKind::Video: return "video";
        case MediaKind::Audio: return "audio";
        case MediaKind::Image: return "image";
        case MediaKind::Sequence: return "sequence";
    }
    return "?";
}

int cmdProbe(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    MediaItem m;
    std::string err;
    if (!probeMedia(args[0], m, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("name:      %s\nkind:      %s\nduration:  %.3f s\n", m.name.c_str(), kindName(m.kind).c_str(), m.duration);
    if (m.hasVideo)
        std::printf("video:     %s %dx%d @ %.3f fps\n", m.videoCodec.c_str(), m.width, m.height, m.fps.toDouble());
    if (m.hasVideo) std::printf("colour:    %s\n", mediaColorSpace(m).label.c_str());
    if (m.hasAudio) std::printf("audio:     %s %d Hz, %d ch\n", m.audioCodec.c_str(), m.sampleRate, m.channels);
    return 0;
}

// A file named in UTF-8 (as every name here is, the command line's included) opened as fopen opens it: on Windows
// through its wide name, which the narrow fopen would read in the ANSI code page.
FILE* openUtf8(const std::string& path, const char* mode) {
#ifdef Q_OS_WIN
    return _wfopen(QString::fromStdString(path).toStdWString().c_str(), QString::fromLatin1(mode).toStdWString().c_str());
#else
    return std::fopen(path.c_str(), mode);
#endif
}

// The same name as a path the standard library's streams open whole, and a path back as UTF-8.
std::filesystem::path utf8Path(const std::string& path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(QString::fromStdString(path).toStdWString());
#else
    return std::filesystem::path(path);
#endif
}
std::string utf8Of(const std::filesystem::path& path) {
#ifdef Q_OS_WIN
    return QString::fromStdWString(path.wstring()).toStdString();
#else
    return path.string();
#endif
}

int cmdNew(const std::vector<std::string>& args) {
    std::string outPath;
    int w = 1920, h = 1080;
    Rational fps{30, 1};
    bool fpsGiven = false, sizeGiven = false;
    std::string colorSpace;
    double hdrPeak = 1000;
    std::vector<std::string> files;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "-o" && i + 1 < args.size()) outPath = args[++i];
        else if (a == "--size" && i + 1 < args.size()) {
            if (std::sscanf(args[++i].c_str(), "%dx%d", &w, &h) != 2) return usage();
            sizeGiven = true;
        } else if (a == "--fps" && i + 1 < args.size()) {
            if (!parseFps(args[++i], fps)) return usage();
            fpsGiven = true;
        } else if (a == "--color-space" && i + 1 < args.size()) {
            colorSpace = args[++i];
            const ColorSpace* c = findColorSpace(colorSpace);
            if (!c || c->sceneReferred) {
                std::fprintf(stderr, "error: \"%s\" is not a sequence colour space (see `montage-cli colorspaces`)\n",
                             colorSpace.c_str());
                return 1;
            }
        } else if (a == "--hdr-peak" && i + 1 < args.size()) {
            hdrPeak = std::clamp(std::atof(args[++i].c_str()), 100.0, 10000.0);
        } else files.push_back(a);
    }
    if (outPath.empty()) return usage();
    Project p = makeDefaultProject();
    Sequence* s = p.active();
    std::vector<Id> ids;
    for (const auto& f : files) {
        MediaItem m;
        m.id = p.newId();
        std::string err;
        std::string abs = utf8Of(std::filesystem::absolute(utf8Path(f)));
        if (!probeMedia(abs, m, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        // The first video defines the sequence settings unless given explicitly.
        if (ids.empty() && m.hasVideo && m.kind == MediaKind::Video) {
            if (!sizeGiven && m.width > 0) {
                w = m.width;
                h = m.height;
            }
            if (!fpsGiven && m.fps.valid()) fps = m.fps;
        }
        p.media.push_back(m);
        ids.push_back(m.id);
    }
    s = p.active();
    s->width = w;
    s->height = h;
    s->fps = fps;
    if (!colorSpace.empty()) s->colorSpace = colorSpace, s->colorSpaceChosen = true;
    s->hdrPeakNits = hdrPeak;
    FrameTime at = 0;
    for (Id id : ids) {
        auto r = edit::placeMedia(p, *s, id, at, 0, -1, {TrackKind::Video, 0}, {TrackKind::Audio, 0}, false);
        if (!r.ok) {
            std::fprintf(stderr, "warning: %s\n", r.error.c_str());
            continue;
        }
        at = s->duration();
    }
    std::string err;
    if (!saveProject(p, utf8Of(std::filesystem::absolute(utf8Path(outPath))), &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Wrote %s (%zu media, %lld frames)\n", outPath.c_str(), ids.size(), (long long)s->duration());
    return 0;
}

// --from-newer, given with any command: a project a newer Montage saved is used without what this one does not know of it.
bool gFromNewer = false;

// `look`: the command only says what the project holds, so a newer Montage's is read, with a warning, without asking.
bool load(const std::string& path, Project& p, bool look = false) {
    std::string err;
    if (projectFileIsNewer(path)) {
        const std::string lost = unknownText(projectFileOrigin(path), 20);
        const bool goOn = look || gFromNewer;
        std::fprintf(stderr, "%s: %s was saved by a newer version of Montage, and this one does not know all of it%s%s%s\n", goOn ? "warning" : "error",
                     path.c_str(), lost.empty() ? "" : " (", lost.c_str(), lost.empty() ? "" : ")");
        if (!goOn) {
            std::fprintf(stderr, "Update Montage, or give --from-newer to go on without what it does not know.\n");
            return false;
        }
    }
    if (!loadProject(path, p, &err, NewerProject::Read)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return false;
    }
    const bool older = !p.footageChecked;
    checkStereoMedia(p);
    if (const std::vector<std::string> names = footageReadAsBefore(p); older && !names.empty()) {
        std::string list;
        for (const std::string& n : names) list += (list.empty() ? "" : ", ") + n;
        std::fprintf(stderr, "note: read as this project had them, not turned or timed as their files may ask since: %s\n", list.c_str());
    }
    return true;
}

bool writeFile(const std::string& path, const std::string& text) {
    FILE* f = openUtf8(path, "wb");
    if (!f) {
        std::fprintf(stderr, "error: cannot write %s\n", path.c_str());
        return false;
    }
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
    std::printf("Wrote %s\n", path.c_str());
    return true;
}

// Two copies of a project merged from the version both started from (core/ProjectMerge.h).
int cmdMerge(const std::vector<std::string>& args) {
    std::vector<std::string> files;
    std::string out, take = "mine";
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--take" && i + 1 < args.size()) take = args[++i];
        else files.push_back(args[i]);
    }
    if ((files.size() != 2 && files.size() != 3) || out.empty() || (take != "mine" && take != "theirs")) return usage();
    Project mine, theirs;
    MergeBase base;
    if (!load(files[files.size() - 2], mine) || !load(files.back(), theirs)) return 1;
    if (files.size() == 3) {
        if (!load(files[0], base.base)) return 1;
    } else if (!commonMergeBase(mine, theirs, base)) {
        std::fprintf(stderr, "Neither project records the version both started from: give it first (merge base mine theirs -o out)\n");
        return 1;
    } else {
        checkStereoMedia(base.base);
    }
    MergeResult r = mergeProjects(base, mine, theirs);
    if (r.ok && take == "theirs" && !r.conflicts.empty()) {
        std::map<std::string, MergeSide> choices;
        for (const MergeConflict& c : r.conflicts)
            if (c.kind != MergeConflict::Overlap) choices[c.key] = MergeSide::Theirs;
        r = mergeProjects(base, mine, theirs, choices);
    }
    if (!r.ok) {
        std::fprintf(stderr, "%s\n", r.error.c_str());
        return 1;
    }
    int bySide[3] = {0, 0, 0};
    for (const MergeChange& c : r.changes) bySide[int(c.side)]++;
    std::printf("%zu changes (mine %d, theirs %d, both %d), %zu conflicts", r.changes.size(), bySide[0], bySide[1], bySide[2], r.conflicts.size());
    if (!r.renumbered.empty()) std::printf(", %zu of their ids renumbered", r.renumbered.size());
    if (r.newTracks) std::printf(", %d new tracks for their overlapping clips", r.newTracks);
    std::printf("\n");
    for (const MergeConflict& c : r.conflicts)
        std::printf("  conflict: %s%s%s: mine %s, theirs %s -> took %s\n", c.what.c_str(), c.field.empty() ? "" : ", ", c.field.c_str(),
                    c.mine.c_str(), c.theirs.c_str(), c.choice == MergeSide::Both ? "both (theirs on a new track)" : mergeSideName(c.choice));
    std::string err;
    if (!saveProject(r.project, out, &err)) {
        std::fprintf(stderr, "Cannot save %s: %s\n", out.c_str(), err.c_str());
        return 1;
    }
    std::printf("Wrote %s\n", out.c_str());
    return 0;
}

int cmdInfo(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    Project p;
    if (!load(args[0], p, true)) return 1;
    for (const auto& s : p.sequences) {
        std::printf("Sequence \"%s\" %dx%d @ %.3f fps, %d Hz, duration %s%s\n", s.name.c_str(), s.width, s.height,
                    s.fpsValue(), s.sampleRate, formatTimecode(s.duration(), s.fps).c_str(),
                    s.id == p.activeSequence ? " (active)" : "");
        if (s.multicam) std::printf("  multicam: %zu angles, %zu audio sources\n", s.videoTracks.size(), s.audioTracks.size());
        std::printf("  colour: %s%s\n", sequenceColorSpace(s).label.c_str(),
                    sequenceColorSpace(s).hdr() ? (", " + std::to_string(int(s.hdrPeakNits)) + " nits peak").c_str() : "");
        for (auto r : allTracks(s)) {
            const Track* t = trackAt(s, r);
            std::printf("  %-4s %zu clips, %zu transitions\n", t->name.c_str(), t->clips.size(), t->transitions.size());
            for (const auto& c : t->clips)
                std::printf("       [%s - %s] %s%s\n", formatTimecode(c.start, s.fps).c_str(),
                            formatTimecode(c.end(), s.fps).c_str(), c.name.c_str(), c.effects.empty() ? "" : " (fx)");
        }
    }
    return 0;
}

// `render`'s arguments (the project, then its options) made into the project to render, its settings and its stems;
// 0, or the exit code to end with. (`farm submit` takes the same.)
int prepareRender(const std::vector<std::string>& args, Project& p, ExportSettings& st, int& stems) {
    if (args.empty()) return usage();
    std::string projectPath = args[0], outPath, presetName = "H.264 - High Quality", inTc, outTc;
    st = ExportSettings();
    int width = 0, height = 0, crf = -1;
    int64_t bitrate = 0;
    bool twoPass = false;
    std::string vcodec, acodec;
    bool proxies = false, gpuFrames = false;
    double loudness = 0, ceiling = -1;
    bool dialogueGated = false;
    int captionAnimation = -1;  // -1: as the project has it
    bool downmix = false;
    stems = 0;  // 1 per track, 2 per bus, 3 per role
    BurnIn burnIns;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "-o") outPath = next();
        else if (a == "--preset") presetName = next();
        else if (a == "--in") inTc = next();
        else if (a == "--out") outTc = next();
        else if (a == "--width") width = std::atoi(next().c_str());
        else if (a == "--height") height = std::atoi(next().c_str());
        else if (a == "--crf") crf = std::atoi(next().c_str());
        else if (a == "--bitrate") bitrate = std::atoll(next().c_str());
        else if (a == "--two-pass") twoPass = true;
        else if (a == "--hrd") {
            st.hrd = next();
            if (st.hrd != "cbr" && st.hrd != "vbr") return usage();
        } else if (a == "--vbv-maxrate") st.vbvMaxrate = std::atoll(next().c_str());
        else if (a == "--vbv-buffer") st.vbvBuffer = std::atoll(next().c_str());
        else if (a == "--vcodec") vcodec = next();
        else if (a == "--acodec") acodec = next();
        else if (a == "--proxies") proxies = true;
        else if (a == "--gpu") gpuFrames = true;
        else if (a == "--burn-captions") st.burnInCaptions = true;
        else if (a == "--caption-animation") {
            static const char* const names[] = {"none", "word", "highlight", "pop", "one-word"};
            const std::string v = next();
            captionAnimation = -1;
            for (int k = 0; k < 5; ++k)
                if (v == names[k]) captionAnimation = k;
            if (captionAnimation < 0) return usage();
        }
        else if (a == "--embed-captions") st.embedCaptions = true;
        else if (a == "--burn-timecode") burnIns.timecode = true;
        else if (a == "--burn-clip-name") burnIns.clipName = true;
        else if (a == "--burn-text") burnIns.text = next();
        else if (a == "--burn-corner") burnIns.corner = std::clamp(std::atoi(next().c_str()), 0, 5);
        else if (a == "--watermark") burnIns.watermark = next();
        else if (a == "--watermark-corner") burnIns.watermarkCorner = std::clamp(std::atoi(next().c_str()), 0, 5);
        else if (a == "--watermark-opacity") burnIns.watermarkOpacity = std::clamp(std::atof(next().c_str()), 0.0, 1.0);
        else if (a == "--color-space") st.colorSpace = next();
        else if (a == "--loudness") loudness = std::atof(next().c_str());
        else if (a == "--ceiling") ceiling = std::atof(next().c_str());
        else if (a == "--dialogue-gated") dialogueGated = true;
        else if (a == "--downmix-stereo") downmix = true;
        else if (a == "--stems") {
            const std::string v = next();
            stems = v == "tracks" ? 1 : v == "buses" ? 2 : v == "roles" ? 3 : -1;
            if (stems < 0) return usage();
        }
        else return usage();
    }
    if (outPath.empty() || loudness > 0) return usage();
    const ExportPreset* pr = findExportPreset(presetName);
    if (!pr) {
        std::fprintf(stderr, "error: unknown preset \"%s\" (see `montage-cli presets`)\n", presetName.c_str());
        return 1;
    }
    const bool burn = st.burnInCaptions, embed = st.embedCaptions;
    const std::string colorSpace = st.colorSpace, hrdMode = st.hrd;
    const int64_t vbvMaxrate = st.vbvMaxrate, vbvBuffer = st.vbvBuffer;
    if (!colorSpace.empty() && (!findColorSpace(colorSpace) || findColorSpace(colorSpace)->sceneReferred)) {
        std::fprintf(stderr, "error: \"%s\" is not a delivery colour space (see `montage-cli colorspaces`)\n", colorSpace.c_str());
        return 1;
    }
    st = pr->settings;
    st.burnInCaptions = burn;
    st.embedCaptions = embed;
    st.colorSpace = colorSpace;
    st.burnIn = burnIns;
    if (!hrdMode.empty()) st.hrd = hrdMode;
    if (vbvMaxrate > 0) st.vbvMaxrate = vbvMaxrate;
    if (vbvBuffer > 0) st.vbvBuffer = vbvBuffer;
    if (!load(projectPath, p)) return 1;
    if (captionAnimation >= 0)
        for (CaptionTrack& t : p.active()->captionTracks) t.style.animation = captionAnimation;
    const Sequence* s = p.active();
    st.path = outPath;
    if (width > 0) st.width = width;
    if (height > 0) st.height = height;
    if (width > 0 && height <= 0) st.height = int(std::lround(double(width) * s->height / s->width));
    if (crf >= 0) st.crf = crf;
    if (bitrate > 0) st.videoBitrate = bitrate;
    st.twoPass = st.twoPass || twoPass;
    if (!vcodec.empty()) st.videoCodec = vcodec;
    if (!acodec.empty()) st.audioCodec = acodec;
    st.useProxies = proxies;
    if (gpuFrames) {
        std::string why;
        if (gpu::initialize(&why)) st.gpu = true;
        else std::fprintf(stderr, "Frames render on the CPU (no GPU: %s)\n", why.c_str());
    }
    st.loudnessTarget = loudness;
    st.peakCeiling = ceiling;
    st.dialogueGated = dialogueGated;
    st.downmixStereo = downmix;
    if (!inTc.empty() && !parseTimecode(inTc, s->fps, st.in)) return usage();
    if (!outTc.empty() && !parseTimecode(outTc, s->fps, st.out)) return usage();
    if (st.in < 0 && s->inPoint >= 0) st.in = s->inPoint;
    if (st.out < 0 && s->outPoint >= 0) st.out = s->outPoint + 1;  // marks are inclusive
    return 0;
}

int cmdRender(const std::vector<std::string>& args) {
    Project p;
    ExportSettings st;
    int stems = 0;
    if (const int code = prepareRender(args, p, st, stems)) return code;
    const Sequence* s = p.active();
    const std::string outPath = st.path;
    std::signal(SIGINT, [](int) { gCancel = true; });
    std::string err;
    HrdReport hrd;
    const UnreadFootage watch;
    bool ok = exportSequence(
        p, *s, st,
        [](double f, FrameTime) {
            std::fprintf(stderr, "\rRendering... %5.1f%%", f * 100.0);
            std::fflush(stderr);
        },
        &gCancel, &err, nullptr, nullptr, nullptr, nullptr, &hrd);
    std::fprintf(stderr, "\n");
    if (!ok) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Wrote %s\n", outPath.c_str());
    if (hrd.checked) std::printf("Buffer model: %s\n", hrd.summary().c_str());
    if (stems > 0) {
        std::vector<StemFile> files;
        if (!exportStems(
                p, *s, st, stems, &files,
                [](double f, FrameTime) {
                    std::fprintf(stderr, "\rStems... %5.1f%%", f * 100.0);
                    std::fflush(stderr);
                },
                &gCancel, &err)) {
            std::fprintf(stderr, "\nerror: %s\n", err.c_str());
            return 1;
        }
        std::fprintf(stderr, "\n");
        for (const StemFile& f : files) std::printf("Wrote %s\n", f.path.c_str());
    }
    for (const std::string& left : soundLeftOut(watch)) std::fprintf(stderr, "warning: %s\n", left.c_str());
    return 0;
}

// An encode folder (render/EncodeFolders.h): each file that lands in `folder` encoded with a preset into the output
// folder once it has stopped growing, once each (the ledger in the output folder kept across runs). Runs until stopped,
// or with --once until nothing is left to encode or still growing.
int cmdEncodeFolder(const std::vector<std::string>& args) {
    EncodeFolder f;
    double settle = 3;
    bool once = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--preset" && i + 1 < args.size()) f.preset = QString::fromStdString(args[++i]);
        else if (a == "-o" && i + 1 < args.size()) f.output = QFileInfo(QString::fromStdString(args[++i])).absoluteFilePath();
        else if (a == "--settle" && i + 1 < args.size()) settle = std::clamp(std::atof(args[++i].c_str()), 0.0, 3600.0);
        else if (a == "--once") once = true;
        else if (f.input.isEmpty() && !a.empty() && a[0] != '-') f.input = QFileInfo(QString::fromStdString(a)).absoluteFilePath();
        else return usage();
    }
    if (f.input.isEmpty() || f.output.isEmpty() || f.preset.isEmpty()) return usage();
    if (!findExportPreset(f.preset.toStdString())) {
        std::fprintf(stderr, "error: there is no preset \"%s\" (see `montage-cli presets`)\n", f.preset.toUtf8().constData());
        return 1;
    }
    if (!QFileInfo(f.input).isDir()) {
        std::fprintf(stderr, "error: %s is not a folder\n", f.input.toUtf8().constData());
        return 1;
    }
    std::signal(SIGINT, [](int) { gCancel = true; });
    EncodeFolderScan scan(f, qint64(settle * 1000));
    int encoded = 0, failed = 0;
    const auto clock = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    for (bool first = true; !gCancel; first = false) {
        const std::vector<QString> ready = scan.ready(clock());
        for (const QString& name : ready) {
            if (gCancel) break;
            const QString in = QDir(f.input).filePath(name), out = scan.outputFor(name);
            std::string err;
            if (encodeFileWithPreset(in, f.preset, out, &err, [](double p) {
                    std::fprintf(stderr, "\rEncoding... %5.1f%%", p * 100.0);
                    std::fflush(stderr);
                }, &gCancel)) {
                std::fprintf(stderr, "\r");
                scan.markDone(name, out);
                std::printf("Encoded %s to %s\n", in.toUtf8().constData(), out.toUtf8().constData());
                ++encoded;
            } else {
                std::fprintf(stderr, "\nerror: %s: %s\n", in.toUtf8().constData(), err.c_str());
                scan.letGo(name);
                ++failed;
            }
            std::fflush(stdout);
        }
        // (The first look only starts the clock on what is there.)
        if (once && !first && ready.empty() && scan.waiting() == 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(settle > 1 ? 1000 : 200));
    }
    std::printf("%d encoded, %d failed\n", encoded, failed);
    return failed ? 1 : 0;
}

// The render farm (render/RenderFarm.h): jobs sent, listed, cancelled, retried and removed.
bool takeFarmKeyFile(std::vector<std::string>& args, std::string* file, std::string* error);

int cmdFarm(std::vector<std::string> args) {
    {
        std::string keyFile, keyError;
        if (!takeFarmKeyFile(args, &keyFile, &keyError)) {
            std::fprintf(stderr, "error: %s\n", keyError.c_str());
            return 1;
        }
    }
    if (args.size() < 2) return usage();
    const std::string farm = args[0], what = args[1];
    std::string err;
    if (what == "submit") {
        // `render`'s arguments, plus --name.
        std::vector<std::string> rest(args.begin() + 2, args.end());
        std::string name;
        int segments = 1;
        FarmJobExtras extras;
        for (size_t i = 0; i < rest.size();)
            if (rest[i] == "--needs-gpu") {
                extras.gpu = true;
                rest.erase(rest.begin() + long(i));
            } else if (i + 1 < rest.size() && (rest[i] == "--name" || rest[i] == "--segments" || rest[i] == "--memory" || rest[i] == "--notify")) {
                if (rest[i] == "--name") name = rest[i + 1];
                else if (rest[i] == "--segments") segments = std::atoi(rest[i + 1].c_str());
                else if (rest[i] == "--memory") extras.memoryGb = std::atof(rest[i + 1].c_str());
                else extras.notify.push_back(rest[i + 1]);
                rest.erase(rest.begin() + long(i), rest.begin() + long(i) + 2);
            } else {
                ++i;
            }
        for (const std::string& u : extras.notify)
            if (!QUrl(QString::fromStdString(u)).isValid() || (u.rfind("http://", 0) != 0 && u.rfind("https://", 0) != 0)) {
                std::fprintf(stderr, "error: --notify takes a web address (http:// or https://): %s\n", u.c_str());
                return 2;
            }
        if (segments < 1 || segments > 256) {
            std::fprintf(stderr, "error: --segments takes 1 to 256\n");
            return 2;
        }
        Project p;
        ExportSettings st;
        int stems = 0;
        if (const int code = prepareRender(rest, p, st, stems)) return code;
        // (Where the nodes write, as this computer names it; each node maps it to its own.)
        st.path = QFileInfo(QString::fromStdString(st.path)).absoluteFilePath().toStdString();
        if (name.empty()) name = p.active()->name + " - " + QFileInfo(QString::fromStdString(st.path)).fileName().toStdString();
        std::string id;
        if (!submitFarmJob(farm, name, p, p.active()->id, st, stems, &id, &err, segments, &extras)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        if (segments > 1) {
            int made = 0;
            for (const FarmJob& j : farmJobs(farm)) made += j.group == id && j.pass != 1;
            if (made > 1) std::fprintf(stderr, "In %d segments, joined by job %s\n", made, id.c_str());
            else std::fprintf(stderr, "Sent whole: the range is too short to split\n");
            if (made > 1 && exportSegmentsLongGop(st) && !st.twoPass)
                std::fprintf(stderr, "warning: rate control works per segment (a bitrate is kept within each, not across the whole)\n");
        }
        std::printf("%s\n", id.c_str());
        return 0;
    }
    if (what == "jobs" || what == "nodes") {
        if (!openFarm(farm, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        const bool json = args.size() > 2 && args[2] == "--json";
        if (args.size() > 2 && !json) return usage();
        QJsonArray list;
        if (what == "jobs") {
            const std::vector<FarmNodeInfo> answering = farmNodesAnswering(farm);
            for (const FarmJob& j : farmJobs(farm)) {
                const std::string blocked = farmJobBlocked(j, answering);
                if (json) {
                    list.append(QJsonObject{{"id", QString::fromStdString(j.id)}, {"name", QString::fromStdString(j.name)},
                                            {"state", farmStateName(j.state)}, {"progress", j.progress},
                                            {"node", QString::fromStdString(j.node)}, {"output", QString::fromStdString(j.output)},
                                            {"error", QString::fromStdString(j.error)}, {"submittedBy", QString::fromStdString(j.submittedBy)},
                                            {"submitted", QString::fromStdString(j.submitted)}, {"started", QString::fromStdString(j.started)},
                                            {"finished", QString::fromStdString(j.finished)}, {"cancelRequested", j.cancelRequested},
                                            {"needs", QJsonObject{{"codec", QString::fromStdString(j.needs.codec)},
                                                                  {"memoryGb", j.needs.memoryGb},
                                                                  {"gpu", j.needs.gpu}}}});
                    if (!blocked.empty()) {
                        QJsonObject o = list.last().toObject();
                        o["blocked"] = QString::fromStdString(blocked);
                        list[list.size() - 1] = o;
                    }
                    if (j.join) {
                        QJsonObject o = list.last().toObject();
                        o["segments"] = j.segments;
                        list[list.size() - 1] = o;
                    } else if (j.segment > 0) {
                        QJsonObject o = list.last().toObject();
                        o["join"] = QString::fromStdString(j.group);
                        o["segment"] = j.segment;
                        list[list.size() - 1] = o;
                    }
                    continue;
                }
                std::string state = farmStateName(j.state);
                if (j.state == FarmState::Rendering) state += " " + std::to_string(int(j.progress * 100)) + "%" + (j.cancelRequested ? " (cancelling)" : "");
                std::printf("%s  %-16s  %-10s  %s%s%s%s\n", j.id.c_str(), state.c_str(), j.node.c_str(), j.name.c_str(),
                            j.error.empty() || j.state == FarmState::Cancelled ? "" : "  ", j.state == FarmState::Failed ? j.error.c_str() : "",
                            blocked.empty() ? "" : ("  (" + blocked + ")").c_str());
            }
        } else {
            for (const FarmNodeInfo& n : farmNodes(farm)) {
                if (json) {
                    QJsonArray codecs;
                    for (const std::string& c : n.limits.codecs) codecs.append(QString::fromStdString(c));
                    list.append(QJsonObject{{"name", QString::fromStdString(n.name)}, {"host", QString::fromStdString(n.host)},
                                            {"state", QString::fromStdString(n.state)}, {"job", QString::fromStdString(n.job)},
                                            {"updated", QString::fromStdString(n.updated)},
                                            {"limits", QJsonObject{{"codecs", codecs}, {"memoryGb", n.limits.memoryGb}, {"gpu", n.limits.gpu}}}});
                    continue;
                }
                std::printf("%-20s  %-10s  %-24s  %s  (%s)\n", n.name.c_str(), n.state.c_str(), n.job.c_str(), n.updated.c_str(),
                            farmLimitsText(n.limits).c_str());
            }
        }
        if (json) std::printf("%s", QJsonDocument(list).toJson(QJsonDocument::Indented).constData());
        return 0;
    }
    if (what == "notify") {
        FarmNotify n = farmNotifySettings(farm);
        for (size_t i = 2; i < args.size(); ++i) {
            const std::string& a = args[i];
            const std::string v = i + 1 < args.size() ? args[i + 1] : std::string();
            if (a == "--clear") n.urls.clear();
            else if (a == "--add" && !v.empty()) {
                if (std::find(n.urls.begin(), n.urls.end(), v) == n.urls.end()) n.urls.push_back(v);
                ++i;
            } else if (a == "--remove" && !v.empty()) {
                n.urls.erase(std::remove(n.urls.begin(), n.urls.end(), v), n.urls.end());
                ++i;
            } else if (a == "--stall-minutes" && !v.empty()) {
                n.stallSeconds = std::max(0, int(std::lround(std::atof(v.c_str()) * 60)));
                ++i;
            } else return usage();
        }
        if (args.size() > 2 && !setFarmNotifySettings(farm, n, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        for (const std::string& u : n.urls) std::printf("%s\n", u.c_str());
        if (n.stallSeconds > 0) std::fprintf(stderr, "Stalled after %d minutes without progress\n", (n.stallSeconds + 59) / 60);
        else std::fprintf(stderr, "Not told of renders without progress\n");
        return 0;
    }
    if (what == "cancel" || what == "retry" || what == "remove") {
        if (args.size() != 3) return usage();
        const bool ok = what == "cancel" ? cancelFarmJob(farm, args[2], &err) : what == "retry" ? retryFarmJob(farm, args[2], &err)
                                                                                                : removeFarmJob(farm, args[2], &err);
        if (!ok) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        return 0;
    }
    return usage();
}

// --install-service, --remove-service, --print-service, --system, --service-name and (Windows) --service, taken out of
// `args` for `node` and `farm-server`.
struct ServiceAsk {
    bool install = false, remove = false, print = false, system = false, run = false;
    std::string name, user;
};
ServiceAsk takeServiceOptions(std::vector<std::string>& args) {
    ServiceAsk a;
    for (size_t i = 0; i < args.size();) {
        const std::string& x = args[i];
        bool* flag = x == "--install-service" ? &a.install : x == "--remove-service" ? &a.remove : x == "--print-service" ? &a.print
                     : x == "--system"         ? &a.system : x == "--service" ? &a.run : nullptr;
        if (flag) {
            *flag = true;
            args.erase(args.begin() + long(i));
        } else if ((x == "--service-name" || x == "--service-user") && i + 1 < args.size()) {
            (x == "--service-name" ? a.name : a.user) = args[i + 1];
            args.erase(args.begin() + long(i), args.begin() + long(i) + 2);
        } else {
            ++i;
        }
    }
    return a;
}
// The service asked for (installed, removed or printed), running montage-cli with `arguments`: its exit code.
int serviceCommand(const ServiceAsk& ask, const std::string& description, const std::vector<std::string>& arguments) {
    FarmService svc;
    svc.name = ask.name;
    svc.description = description;
    svc.program = QCoreApplication::applicationFilePath().toStdString();
    svc.arguments = arguments;
    svc.system = ask.system;
    svc.user = ask.user;
    std::string err, said;
    if (ask.print) {
        if (!validServiceConfig(svc, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 2;
        }
        const FarmServiceFiles f = farmServiceFiles(svc);
        std::printf("# %s\n%s", f.where.c_str(), f.definition.c_str());
        if (!f.definition.empty() && f.definition.back() != '\n') std::printf("\n");
        if (!f.environmentWhere.empty())
            std::printf("# %s (readable by its owner only)\n%s...\n", f.environmentWhere.c_str(),
                        f.environment.rfind("MONTAGE_FARM_KEY=", 0) == 0 ? "MONTAGE_FARM_KEY=" : "");
        return 0;
    }
    const bool ok = ask.remove ? removeFarmService(svc.name, svc.system, &err) : installFarmService(svc, &err, &said);
    if (!ok) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::fprintf(stderr, "%s\n", ask.remove ? ("Removed the service " + svc.name).c_str() : said.c_str());
    return 0;
}
std::string absolutePath(const std::string& path) {
    return FarmStore::isServer(path) ? path : QFileInfo(QString::fromStdString(path)).absoluteFilePath().toStdString();
}
// --key-file FILE taken out of `args`: the farm server's key read from it, for an address given without one, so the key
// is never in the command line (where every user of the computer can read it). False with `error` when it cannot be read.
bool takeFarmKeyFile(std::vector<std::string>& args, std::string* file, std::string* error) {
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == "--key-file") {
            *file = QFileInfo(QString::fromStdString(args[i + 1])).absoluteFilePath().toStdString();
            args.erase(args.begin() + long(i), args.begin() + long(i) + 2);
            QFile f(QString::fromStdString(*file));
            const QByteArray key = f.open(QIODevice::ReadOnly) ? farmKeyText(f.read(4096)) : QByteArray();
            if (key.isEmpty()) {
                *error = "Cannot read the farm's key from " + *file;
                return false;
            }
            qputenv("MONTAGE_FARM_KEY", key);
            return true;
        }
    return true;
}
void onStopSignals() {
    std::signal(SIGINT, [](int) { gCancel = true; });
    std::signal(SIGTERM, [](int) { gCancel = true; });  // (a service manager's stop)
}

// A render node on the farm: its waiting jobs rendered one at a time until Ctrl+C (or, --once, until none waits).
int cmdNode(std::vector<std::string> args) {
    const ServiceAsk service = takeServiceOptions(args);
    std::string keyFile, keyError;
    if (!takeFarmKeyFile(args, &keyFile, &keyError)) {
        std::fprintf(stderr, "error: %s\n", keyError.c_str());
        return 1;
    }
    if (args.empty()) return usage();
    FarmNodeOptions o;
    o.farm = args[0];
    std::vector<std::string> serviceArgs{"node", absolutePath(args[0])};
    bool hwDecode = true;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--name") o.name = next();
        else if (a == "--once") o.once = true;
        else if (a == "--poll") o.pollMs = std::max(100, int(std::atof(next().c_str()) * 1000));
        else if (a == "--certificates") o.certificates = absolutePath(next());
        else if (a == "--codecs") {
            for (const QString& c : QString::fromStdString(next()).split(',', Qt::SkipEmptyParts)) o.limits.codecs.push_back(c.trimmed().toStdString());
            if (o.limits.codecs.empty()) {
                std::fprintf(stderr, "error: --codecs takes a list (libx264,prores_ks or h264,prores)\n");
                return 2;
            }
        } else if (a == "--memory") {
            o.limits.memoryGb = std::atof(next().c_str());
            if (o.limits.memoryGb <= 0) {
                std::fprintf(stderr, "error: --memory takes the memory in GB the node's jobs may need\n");
                return 2;
            }
        } else if (a == "--gpu") {
            const std::string v = next();
            if (v != "yes" && v != "no") {
                std::fprintf(stderr, "error: --gpu takes yes or no\n");
                return 2;
            }
            o.limits.gpu = hwDecode = v == "yes";
        } else if (a == "--map") {
            FarmPathMap m;
            if (!parseFarmPathMap(next(), m)) {
                std::fprintf(stderr, "error: --map takes from=to\n");
                return 2;
            }
            o.maps.push_back(m);
        } else if (a == "--output-folder") {
            const std::string f = next();
            if (f.empty()) {
                std::fprintf(stderr, "error: --output-folder takes a folder its jobs may write in\n");
                return 2;
            }
            o.outputs.push_back(absolutePath(f));
        } else return usage();
    }
    // (The service runs with the same options, its folders as this computer names them now.)
    for (size_t i = 1; i < args.size(); ++i) {
        serviceArgs.push_back(args[i]);
        if ((args[i] == "--certificates" || args[i] == "--output-folder") && i + 1 < args.size()) serviceArgs.push_back(absolutePath(args[++i]));
    }
    if (service.install || service.remove || service.print) {
        ServiceAsk ask = service;
        if (ask.name.empty()) ask.name = o.name.empty() ? "montage-node" : "montage-node-" + QString::fromStdString(o.name).toLower().replace(QRegularExpression(QStringLiteral("[^a-z0-9_.-]+")), QStringLiteral("-")).toStdString();
        // A node installed to run unattended writes only in the folders it names, and one for the whole computer never
        // as its all-powerful account.
        if (service.install && o.outputs.empty()) {
            std::fprintf(stderr, "error: a node installed as a service writes only in the folders it is given: name at least one (--output-folder FOLDER)\n");
            return 2;
        }
#if defined(_WIN32)
        const bool account = true;  // (a Windows service is always for the whole computer)
#else
        const bool account = service.system;
#endif
        if (account && (service.install || service.print)) {
            std::string why;
            ask.user = farmServiceUser(ask.name, service.user, &why);
            if (ask.user.empty()) {
                std::fprintf(stderr, "error: %s\n", why.c_str());
                return 2;
            }
        }
        // A key file is this user's: a node that runs as another account may not be let read it, and would be started
        // again and again. That one gets the key in a file of its own, as with a key in the address (farmServiceFiles).
        if (!keyFile.empty()) {
            QUrl url(QString::fromStdString(serviceArgs[1]));
            if (account && FarmStore::isServer(serviceArgs[1])) {
                const QByteArray key = qgetenv("MONTAGE_FARM_KEY");
                if (url.userName().isEmpty() && QString::fromUtf8(key).toUtf8() != key) {
                    std::fprintf(stderr, "error: the farm's key in %s is not text in UTF-8, and cannot be kept for the service's account\n", keyFile.c_str());
                    return 2;
                }
                if (url.userName().isEmpty()) url.setUserName(QString::fromUtf8(key), QUrl::DecodedMode);
                serviceArgs[1] = url.toString(QUrl::FullyEncoded).toStdString();
            } else {
                serviceArgs.insert(serviceArgs.end(), {"--key-file", keyFile});
            }
        }
        return serviceCommand(ask, "Montage render node on " + FarmStore::shown(o.farm), serviceArgs);
    }
    // (A node kept off its GPU decodes in software too.)
    if (!hwDecode) setHwDecodeMode(HwDecodeMode::Off);
    onStopSignals();
    o.log = [](const std::string& line) {
        std::printf("%s  %s\n", QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")).toUtf8().constData(), line.c_str());
        std::fflush(stdout);
    };
    auto runNode = [&o](const std::function<bool()>& stopped) {
        o.stopped = stopped;
        std::string err;
        int rendered = 0;
        if (!runFarmNode(o, &rendered, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        return 0;
    };
    if (service.run) {
        int code = 0;
        if (runAsWindowsService(service.name.empty() ? "montage-node" : service.name,
                                [&](const std::function<bool()>& stopped) { return runNode([stopped] { return stopped() || gCancel.load(); }); }, &code))
            return code;
        std::fprintf(stderr, "error: --service is for the service manager to start it (Windows)\n");
        return 2;
    }
    // Ctrl+C: the job rendering is given back for another node, and the node ends.
    return runNode([] { return gCancel.load(); });
}

// The farm's shared job database on this computer (render/FarmServer.h), until Ctrl+C.
int cmdFarmServer(std::vector<std::string> args) {
    const ServiceAsk service = takeServiceOptions(args);
    FarmServerOptions o;
    std::vector<std::string> serviceArgs{"farm-server"};
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--database") o.database = absolutePath(next());
        else if (a == "--key-file") o.keyFile = absolutePath(next());
        else if (a == "--open") o.open = true;
        else if (a == "--address") o.address = next();
        else if (a == "--port") o.port = std::atoi(next().c_str());
        else if (a == "--no-watch") o.watch = false;
        else return usage();
    }
    if (o.database.empty() || o.port < 0 || o.port > 65535) return usage();
    serviceArgs.insert(serviceArgs.end(), {"--database", o.database});
    if (!o.keyFile.empty()) serviceArgs.insert(serviceArgs.end(), {"--key-file", o.keyFile});
    if (o.open) serviceArgs.push_back("--open");
    if (!o.address.empty()) serviceArgs.insert(serviceArgs.end(), {"--address", o.address});
    serviceArgs.insert(serviceArgs.end(), {"--port", std::to_string(o.port)});
    if (!o.watch) serviceArgs.push_back("--no-watch");
    if (service.install || service.remove || service.print) {
        ServiceAsk ask = service;
        if (ask.name.empty()) ask.name = "montage-farm-server";
        // (Made now, so the key is said here rather than in the service's log.)
        std::string key, err;
        if (!o.open && service.install && !farmServerKey(o.keyFile.empty() ? o.database + ".key" : o.keyFile, &key, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        const int code = serviceCommand(ask, "Montage render farm server", serviceArgs);
        if (code == 0 && service.install)
            std::printf("%s\n", farmServerUrl(QSysInfo::machineHostName().toStdString(), o.port ? o.port : 7451, key).c_str());
        return code;
    }
    o.log = [](const std::string& line) {
        std::fprintf(stderr, "%s  %s\n", QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")).toUtf8().constData(), line.c_str());
    };
    auto runServer = [&o](const std::function<bool()>& stopped) {
        std::string err;
        const bool ok = runFarmServer(o, stopped, &err, [&o](int port, const std::string& key) {
            // The farm's name for controllers and nodes: this computer's name, or its address.
            const std::string host = o.address.empty() || o.address == "0.0.0.0" || o.address == "::" ? QSysInfo::machineHostName().toStdString() : o.address;
            std::printf("%s\n", farmServerUrl(host, port, key).c_str());
            std::fflush(stdout);
        });
        if (!ok) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        return 0;
    };
    if (service.run) {
        int code = 0;
        if (runAsWindowsService(service.name.empty() ? "montage-farm-server" : service.name,
                                [&](const std::function<bool()>& stopped) { return runServer([stopped] { return stopped() || gCancel.load(); }); }, &code))
            return code;
        std::fprintf(stderr, "error: --service is for the service manager to start it (Windows)\n");
        return 2;
    }
    onStopSignals();
    return runServer([] { return gCancel.load(); });
}

std::atomic<bool> gStopSending{false};

int cmdSt2110(const std::vector<std::string>& args) {
    using namespace montage::output;
    std::string modeName = "1080p25";
    int depth = 10, channels = 2, seconds = 0;
    double jpegXsBpp = 0;
    bool slices = false, aes3 = false;
    bool nmosOn = true;
    st2110::SenderOptions so = st2110::SenderOptions{};
    nmos::NodeOptions no;
    no.label = QStringLiteral("Montage test signal");
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        auto endpoint = [&](st2110::Endpoint& e) {
            const std::string t = next();
            if (!st2110::parseEndpoint(t, e)) {
                std::fprintf(stderr, "error: not an IPv4 address and port: %s\n", t.c_str());
                return false;
            }
            return true;
        };
        if (a == "--mode") modeName = next();
        else if (a == "--depth") depth = std::atoi(next().c_str()) == 8 ? 8 : 10;
        else if (a == "--channels") channels = std::atoi(next().c_str()) == 8 ? 8 : 2;
        else if (a == "--seconds") seconds = std::max(0, std::atoi(next().c_str()));
        else if (a == "--video") { if (!endpoint(so.video)) return 2; }
        else if (a == "--audio") { if (!endpoint(so.audio)) return 2; }
        else if (a == "--data") { if (!endpoint(so.anc)) return 2; }
        else if (a == "--video2") { if (!endpoint(so.video2)) return 2; so.redundant = true; }
        else if (a == "--audio2") { if (!endpoint(so.audio2)) return 2; so.redundant = true; }
        else if (a == "--data2") { if (!endpoint(so.anc2)) return 2; so.redundant = true; }
        else if (a == "--send-interface2") so.interfaceAddress2 = next();
        else if (a == "--interface") so.interfaceAddress = next();
        else if (a == "--ttl") so.ttl = std::clamp(std::atoi(next().c_str()), 1, 255);
        else if (a == "--no-nmos") nmosOn = false;
        else if (a == "--nmos-port") no.port = std::atoi(next().c_str());
        else if (a == "--label") no.label = QString::fromStdString(next());
        else if (a == "--registry") no.registry = QString::fromStdString(next());
        else if (a == "--domain") no.domain = QString::fromStdString(next());
        else if (a == "--dns-server") no.dnsServer = QString::fromStdString(next());
        else if (a == "--allow-controller") no.allowedControllers << QString::fromStdString(next());
        else if (a == "--receivers") no.receivers = true;
        else if (a == "--interface2") no.interface2 = QString::fromStdString(next());
        else if (a == "--jpeg-xs") jpegXsBpp = std::atof(next().c_str());
        else if (a == "--slices") slices = true;
        else if (a == "--aes3") aes3 = true;
        else if (a == "--metadata") { if (!endpoint(so.metadata)) return 2; so.sendMetadata = true; }
        else if (a == "--metadata2") { if (!endpoint(so.metadata2)) return 2; }
        else return usage();
    }
    if (no.receivers && !nmosOn) {
        std::fprintf(stderr, "error: --receivers needs the NMOS node\n");
        return 2;
    }
    const auto modes = standardModes();
    const Mode* mode = findMode(modes, modeName);
    if (!mode) {
        std::fprintf(stderr, "error: no mode %s (1080p25, 1080i50, 720p59.94, 2160p25...)\n", modeName.c_str());
        return 2;
    }
    st2110::VideoFormat vf;
    vf.width = mode->width, vf.height = mode->height, vf.fps = mode->fps, vf.interlaced = mode->interlaced, vf.depth = depth;
    if (jpegXsBpp != 0) {
        if (!jpegXsAvailable()) {
            std::fprintf(stderr, "error: this build has no JPEG XS (SVT-JPEG-XS)\n");
            return 2;
        }
        vf.codec = "jxsv", vf.bpp = jpegXsBpp, vf.packetMode = slices ? 1 : 0;
    }
    if (so.sendMetadata) so.metadataTypes = {st2110::kFrameItemType};
    st2110::AudioFormat af;
    af.channels = channels;
    if (aes3) af.aes3 = true, af.packetUs = channels > 6 ? 125 : 1000;  // (ST 2110-31: 8 subframes fit 125 µs packets)
    // 75 % colour bars (BT.709): white, yellow, cyan, green, magenta, red, blue.
    const PixelFormat format = depth == 10 ? PixelFormat::V210 : PixelFormat::Uyvy8;
    video::Ycbcr422 bars(vf.width, vf.height);
    static const double rgb[7][3] = {{.75, .75, .75}, {.75, .75, 0}, {0, .75, .75}, {0, .75, 0}, {.75, 0, .75}, {.75, 0, 0}, {0, 0, .75}};
    for (int x = 0; x < vf.width; ++x) {
        const double* c = rgb[std::min(6, x * 7 / vf.width)];
        const double y = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
        const double cb = (c[2] - y) / 1.8556, cr = (c[0] - y) / 1.5748;
        for (int row = 0; row < vf.height; ++row) {
            bars.y[size_t(row) * size_t(vf.width) + size_t(x)] = uint16_t(std::lround((16 + 219 * y) * 256));
            if (x % 2 == 0) {
                bars.cb[size_t(row) * size_t(bars.chromaWidth()) + size_t(x / 2)] = uint16_t(std::lround((128 + 224 * cb) * 256));
                bars.cr[size_t(row) * size_t(bars.chromaWidth()) + size_t(x / 2)] = uint16_t(std::lround((128 + 224 * cr) * 256));
            }
        }
    }
    std::vector<uint8_t> picture(frameBytes(format, vf.width, vf.height));
    if (format == PixelFormat::V210) video::packV210(bars, picture.data(), rowBytes(format, vf.width));
    else video::packUyvy(bars, picture.data(), rowBytes(format, vf.width));

    std::mutex m;
    st2110::SenderOptions pending = so;
    bool reopen = false;
    st2110::Sender sender;
    std::string err;
    if (!sender.open(so, vf, af, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Sending %s, PTP time from the %s\n\n%s\n%s\n%s\n%s%s", mode->name.c_str(), sender.clockSource().c_str(), sender.sdpVideo().c_str(),
                sender.sdpAudio().c_str(), sender.sdpAnc().c_str(), sender.sdpMetadata().c_str(), so.sendMetadata ? "\n" : "");
    std::fflush(stdout);
    std::signal(SIGINT, [](int) { gStopSending = true; });
    std::thread sending([&] {
        // A 1 kHz tone at -20 dBFS on every channel, and the time of day as time code.
        std::vector<float> tone;
        int64_t sample = 0, frame = 0;
        const double fps = vf.fps.toDouble();
        const int64_t day = int64_t(std::llround(fps * 86400));
        const int64_t start = int64_t(std::fmod(double(st2110::ptpNowNs() - 37 * int64_t(1000000000)) / 1e9, 86400.0) * fps);
        while (!gStopSending) {
            {
                std::lock_guard lock(m);
                if (reopen) {
                    reopen = false;
                    std::string why;
                    if (!sender.open(pending, vf, af, &why)) std::fprintf(stderr, "error: %s\n", why.c_str());
                    else std::printf("Now sending to %s\n", st2110::endpointText(pending.video).c_str());
                    std::fflush(stdout);
                }
            }
            const int n = int(std::llround(double(frame + 1) * 48000 / fps) - std::llround(double(frame) * 48000 / fps));
            tone.resize(size_t(n) * size_t(channels));
            for (int i = 0; i < n; ++i, ++sample)
                for (int c = 0; c < channels; ++c) tone[size_t(i) * size_t(channels) + size_t(c)] = float(0.1 * std::sin(2 * M_PI * 1000 * double(sample) / 48000));
            const Timecode tc = timecodeOf((start + frame) % day, vf.fps);
            if (sender.isOpen() && sender.options().sendMetadata) sender.setNextMetadata({st2110::frameItem(frame, tc)});
            if (!sender.isOpen() || !sender.send(picture.data(), rowBytes(format, vf.width), format, tone.data(), n, &tc, {}, &gStopSending))
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            ++frame;
        }
    });
    // The receivers: what a controller connects them to, received, and a line a second on what came.
    std::vector<st2110::SdpStream> inStreams;
    st2110::InputOptions inOptions;
    bool reconnect = false;
    std::thread receiving([&] {
        st2110::Input in;
        auto last = std::chrono::steady_clock::now();
        int64_t frames = 0;
        while (!gStopSending) {
            {
                std::lock_guard lock(m);
                if (reconnect) {
                    reconnect = false;
                    in.close();
                    frames = 0;
                    std::string why;
                    if (!inStreams.empty() && !in.open(inStreams, inOptions, &why)) std::fprintf(stderr, "Not receiving: %s\n", why.c_str());
                    else if (in.isOpen()) std::printf("Receiving %dx%d%s from %s%s\n", in.video().width, in.video().height, in.video().interlaced ? "i" : "p",
                                                      st2110::endpointText(inStreams[0].path[0]).c_str(), inStreams[0].redundant() ? " (two paths)" : "");
                    else std::printf("Receivers disconnected\n");
                    std::fflush(stdout);
                }
            }
            if (!in.isOpen()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            st2110::InputFrame f;
            if (in.next(f, 100)) ++frames;
            if (std::chrono::steady_clock::now() - last >= std::chrono::seconds(1)) {
                last = std::chrono::steady_clock::now();
                const st2110::InputStats st = in.stats();
                char tc[32] = "";
                if (f.hasTimecode)
                    std::snprintf(tc, sizeof tc, ", time code %02d:%02d:%02d%c%02d", f.timecode.hours, f.timecode.minutes, f.timecode.seconds,
                                  f.timecode.dropFrame ? ';' : ':', f.timecode.frames);
                std::printf("Received %lld frames (%lld incomplete, %lld packets lost after merging)%s\n", (long long)frames, (long long)st.incomplete,
                            (long long)st.lost, tc);
                std::fflush(stdout);
            }
        }
        in.close();
    });
    nmos::Node node;
    if (nmosOn) {
        node.onReceiverActivated = [&](const nmos::ReceiverConnection&) {
            QString why;
            std::vector<st2110::SdpStream> streams = node.receiverStreams(&why);
            if (!why.isEmpty()) std::fprintf(stderr, "A receiver's transport file: %s\n", why.toUtf8().constData());
            // (each path's interface: with the second leg alone, it is the first path)
            const QStringList interfaces = node.receiverInterfaces();
            std::lock_guard lock(m);
            inStreams = std::move(streams);
            inOptions.interfaceAddress[0] = interfaces.value(0).toStdString();
            inOptions.interfaceAddress[1] = interfaces.value(1).toStdString();
            reconnect = true;
        };
        node.setStreams(sender.videoFormat(), af, so, true);
        node.onActivated = [&](const st2110::SenderOptions& o) {
            std::lock_guard lock(m);
            pending = o;
            reopen = true;
        };
        node.onRegistered = [&](bool on) {
            std::printf("%s %s\n", on ? "Registered with" : "No longer registered", node.registry().toUtf8().constData());
            std::fflush(stdout);
        };
        QString why;
        if (!node.start(no, &why)) {
            std::fprintf(stderr, "error: %s\n", why.toUtf8().constData());
            gStopSending = true;
            sending.join();
            receiving.join();
            return 1;
        }
        std::printf("NMOS node at %s (IS-04 v1.3, IS-05 v1.1)\n", node.apiUrl().toUtf8().constData());
        std::fflush(stdout);
    }
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [] {
        if (gStopSending) QCoreApplication::quit();
    });
    poll.start(100);
    if (seconds > 0) QTimer::singleShot(seconds * 1000, [] { gStopSending = true; });
    QCoreApplication::exec();
    gStopSending = true;
    sending.join();
    receiving.join();
    node.stop();
    return 0;
}

int cmdFrame(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string tc = "0", outPath;
    StillOptions so;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--at" && i + 1 < args.size()) tc = args[++i];
        else if (args[i] == "-o" && i + 1 < args.size()) outPath = args[++i];
        else if (args[i] == "--rendition" && i + 1 < args.size()) so.rendition = args[++i];
        else if (args[i] == "--gain-map") so.gainMap = true;
        else return usage();
    }
    if (outPath.empty()) return usage();
    Project p;
    if (!load(args[0], p)) return 1;
    FrameTime t = 0;
    if (!parseTimecode(tc, p.active()->fps, t)) return usage();
    std::string err;
    if (!exportStill(p, *p.active(), t, outPath, &err, so)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Wrote %s\n", outPath.c_str());
    return 0;
}

int cmdScenes(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    double sensitivity = 0.5;
    for (size_t i = 1; i < args.size(); ++i)
        if (args[i] == "--sensitivity" && i + 1 < args.size()) sensitivity = std::atof(args[++i].c_str());
    MediaItem m;
    std::string err;
    if (!probeMedia(args[0], m, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    Rational fps = m.fps.valid() ? m.fps : Rational{30, 1};
    auto cuts = detectSceneCuts(args[0], sensitivity, {}, &gCancel, &err);
    if (!err.empty()) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    for (double t : cuts) std::printf("%s  %.3f s\n", formatTimecode(FrameTime(std::llround(t * fps.toDouble())), fps).c_str(), t);
    std::fprintf(stderr, "%zu scene cut(s)\n", cuts.size());
    return 0;
}

int cmdProxy(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string out;
    ProxyOptions o;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--width" && i + 1 < args.size()) {
            const std::string w = args[++i];
            o.maxWidth = w == "half" ? 0 : w == "quarter" ? -1 : std::max(16, std::atoi(w.c_str()));
        } else if (args[i] == "--format" && i + 1 < args.size()) {
            if (!parseProxyFormat(args[++i], o.format)) {
                std::fprintf(stderr, "error: --format is h264, prores_proxy, dnxhr_lb, hevc10 or apv\n");
                return 2;
            }
        } else if (args[i] == "--sound") o.sound = true;
        else return usage();
    }
    if (out.empty()) return usage();
    std::string err;
    bool ok = createProxy(args[0], out, o, [](double f) {
        std::fprintf(stderr, "\rProxy... %5.1f%%", f * 100.0);
        std::fflush(stderr);
    }, &gCancel, &err);
    std::fprintf(stderr, "\n");
    if (!ok) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Wrote %s\n", out.c_str());
    return 0;
}

int cmdLoudness(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string err;
    auto buf = decodeAudio(args[0], 48000, &err);
    if (!buf) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    LoudnessResult r = measureLoudness(*buf);
    if (!r.valid) std::printf("Integrated: silent (below -70 LUFS)\n");
    else std::printf("Integrated: %.1f LUFS\n", r.integrated);
    std::printf("Peak:       %.1f dBFS\n", r.truePeakDb);
    return 0;
}

// montage-cli ltc <file> [--seconds N] | ltc -o out.wav --start TC --duration S [--fps R] [--rate HZ]
int cmdRepair(const std::vector<std::string>& args) {
    std::string in, reference, out;
    bool overwrite = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const bool more = i + 1 < args.size();
        if (args[i] == "-o" && more) out = args[++i];
        else if (args[i] == "--overwrite") overwrite = true;
        else if (args[i] == "--reference" && more) reference = args[++i];
        else if (in.empty() && args[i][0] != '-') in = args[i];
        else return usage();
    }
    if (in.empty()) return usage();
    const QString file = QString::fromStdString(in);
    const RepairCheck check = checkRecording(file);
    if (check.kind == RepairKind::None) {
        std::printf("%s\n", check.problem.isEmpty() ? "Nothing to repair: it opens" : qPrintable(check.problem));
        return check.problem.isEmpty() ? 0 : 1;
    }
    std::printf("%s\n", qPrintable(check.problem));
    const QString target = out.empty() ? repairedPath(file) : QString::fromStdString(out);
    if (QFileInfo::exists(target) && !overwrite && !sameFile(target, file)) {
        std::fprintf(stderr, "error: %s exists (pass --overwrite to replace it)\n", qPrintable(target));
        return 1;
    }
    RepairReport report;
    QString err;
    if (!repairRecording(file, QString::fromStdString(reference), target, &report, &err)) {
        std::fprintf(stderr, "error: %s\n", qPrintable(err));
        return 1;
    }
    std::printf("Repaired: %s\n  %.2f s", qPrintable(target), report.seconds);
    if (report.videoFrames) std::printf(", %d frames", report.videoFrames);
    if (report.audioSamples) std::printf(", %lld sound samples", static_cast<long long>(report.audioSamples));
    std::printf("; %lld bytes used, %lld left at the end\n", static_cast<long long>(report.bytesUsed), static_cast<long long>(report.bytesLeft));
    if (report.timecode >= 0) std::printf("  Start timecode from the camera's sidecar: %.3f s\n", report.timecode);
    for (const QString& n : report.notes) std::printf("  %s\n", qPrintable(n));
    return 0;
}

int cmdLtc(const std::vector<std::string>& args) {
    std::string in, out, start = "00:00:00:00";
    double seconds = 30, duration = 0;
    Rational fps{25, 1};
    int rate = 48000;
    bool nonDrop = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const bool more = i + 1 < args.size();
        if (args[i] == "-o" && more) out = args[++i];
        else if (args[i] == "--non-drop") nonDrop = true;
        else if (args[i] == "--seconds" && more) seconds = std::atof(args[++i].c_str());
        else if (args[i] == "--start" && more) start = args[++i];
        else if (args[i] == "--duration" && more) duration = std::atof(args[++i].c_str());
        else if (args[i] == "--rate" && more) rate = std::atoi(args[++i].c_str());
        else if (args[i] == "--fps" && more) {
            if (!parseFps(args[++i], fps)) return usage();
        } else if (in.empty() && args[i][0] != '-') in = args[i];
        else return usage();
    }
    std::string err;
    if (!out.empty()) {
        Rational ltc;
        int per = 1;
        FrameTime first = 0;
        if (!ltcRateFor(fps, ltc, per) || per != 1) {
            std::fprintf(stderr, "error: LTC runs at 23.976, 24, 25, 29.97 or 30 frames a second\n");
            return 1;
        }
        const int base = int(std::lround(ltc.toDouble()));
        const bool drop = !nonDrop && ltc.den != 1 && base == 30;
        LtcFrame label;
        char sep = ':';
        if (duration <= 0 || rate < 8000 ||
            std::sscanf(start.c_str(), "%d:%d:%d%c%d", &label.hours, &label.minutes, &label.seconds, &sep, &label.frames) != 5 ||
            label.hours > 23 || label.minutes > 59 || label.seconds > 59 || label.frames >= base)
            return usage();
        label.dropFrame = drop;
        first = ltcFrameNumber(label, base);
        if (!writeLtcWav(out, first, int64_t(std::ceil(duration * ltc.toDouble())), ltc, drop, rate, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        std::printf("Wrote %s: LTC from %s at %d/%d%s\n", out.c_str(), ltcLabel(ltcFrameAt(first, base, drop)).c_str(), ltc.num, ltc.den,
                    drop ? " drop frame" : "");
        return 0;
    }
    if (in.empty()) return usage();
    LtcReading r;
    if (!readLtc(in, r, &err, std::clamp(seconds, 1.0, 600.0))) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Channel:    %d\n", r.channel + 1);
    std::printf("Rate:       %d/%d%s\n", r.fps.num, r.fps.den, r.dropFrame ? " drop frame" : "");
    std::printf("File start: %s\n", r.startLabel().c_str());
    std::printf("First word: %s at %.3f s (%d words in step)\n", r.label.c_str(), r.at, r.words);
    if (std::fabs(r.speed - 1) > 1e-4) std::printf("Speed:      %.5f of the sound's clock\n", r.speed);
    return 0;
}

// montage-cli import <timeline.xml|.fcpxml|.otio|.edl> -o project.montage [--fps N]
int cmdImport(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string in = args[0], out;
    Rational fps{30, 1};
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--fps" && i + 1 < args.size()) {
            if (!parseFps(args[++i], fps)) return usage();
        } else return usage();
    }
    if (out.empty()) return usage();
    if (std::filesystem::is_directory(utf8Path(in))) in += "/Info.fcpxml";  // an .fcpxmld bundle
    std::ifstream f(utf8Path(in), std::ios::binary);
    if (!f) {
        std::fprintf(stderr, "error: cannot read %s\n", in.c_str());
        return 1;
    }
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    Project p;
    p.name = utf8Of(utf8Path(in).stem());
    const MediaProber prober = [](const std::string& file, MediaItem& m) { return probeMedia(file, m, nullptr); };
    const std::string ext = utf8Of(utf8Path(in).extension());
    ImportResult r = ext == ".edl"                         ? importEdl(p, text, fps, prober, utf8Of(utf8Path(in).parent_path()))
                     : ext == ".xml" || ext == ".fcpxml" ? importXmlTimeline(p, text, prober)
                                                         : importOtio(p, text, prober);
    if (!r.ok) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    for (const auto& o : r.offline) std::fprintf(stderr, "offline: %s\n", o.c_str());
    for (const auto& w : r.warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
    if (!saveProject(p, out)) {
        std::fprintf(stderr, "error: cannot write %s\n", out.c_str());
        return 1;
    }
    std::printf("Imported %d clips into %s\n", r.clips, out.c_str());
    return 0;
}

int cmdInterchange(const std::vector<std::string>& args, const std::string& format) {
    if (args.empty()) return usage();
    std::string out, version = "1.15";
    for (size_t i = 1; i < args.size(); ++i)
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--version" && i + 1 < args.size()) version = args[++i];
    Project p;
    if (!load(args[0], p)) return 1;
    // Each compositing graph's clip rendered to a file beside the export (standard output: beside the project).
    std::string err;
    if (!bakeCompositeClips(p, p.active()->id, out.empty() ? args[0] : out, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    const Sequence& s = *p.active();
    const std::string text = format == "otio"     ? exportOtio(p, s)
                             : format == "xml"    ? exportFcp7Xml(p, s)
                             : format == "fcpxml" ? exportFcpXml(p, s, version)
                                                  : exportEdl(p, s);
    if (out.empty()) {
        std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }
    return writeFile(out, text) ? 0 : 1;
}

int cmdAaf(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string out;
    AafExportOptions options;
    bool mediaOption = false;  // --drive, --codec, --handles, --bake: only with --avid-media
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--no-picture") options.picture = false;
        else if (args[i] == "--bake-automation") options.bakeAutomation = true;
        else if (args[i] == "--avid-media") options.avid.enabled = true;
        else if (args[i] == "--drive" && i + 1 < args.size()) options.avid.drive = args[++i], mediaOption = true;
        else if (args[i] == "--codec" && i + 1 < args.size()) options.avid.codec = args[++i], mediaOption = true;
        else if (args[i] == "--handles" && i + 1 < args.size()) {
            const std::string& n = args[++i];
            if (n.empty() || n.find_first_not_of("0123456789") != std::string::npos) return usage();
            options.avid.handles = std::atoi(n.c_str());
            mediaOption = true;
        } else if (args[i] == "--bake") options.avid.bake = mediaOption = true;
        else return usage();
    }
    if (out.empty() || (mediaOption && !options.avid.enabled)) return usage();
    Project p;
    if (!load(args[0], p)) return 1;
    std::signal(SIGINT, [](int) { gCancel = true; });
    AafExportResult r;
    std::string err;
    if (options.picture && !bakeCompositeClips(p, p.active()->id, out, &err, nullptr, &gCancel)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    const bool ok = exportAaf(
        p, *p.active(), out, &r,
        [](double f, FrameTime) {
            std::fprintf(stderr, "\rAAF... %5.1f%%", f * 100.0);
            std::fflush(stderr);
        },
        &gCancel, &err, options);
    std::fprintf(stderr, "\n");
    if (!ok) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    for (const std::string& w : r.warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
    if (!r.mediaFolder.empty()) std::printf("Media in %s\n", r.mediaFolder.c_str());
    std::printf("Wrote %s: %d audio tracks, %d clips, %d crossfades, %zu media files; %d video tracks, %d clips, %d dissolves\n",
                out.c_str(), r.audioTracks, r.clips, r.transitions, r.mediaFiles.size(), r.videoTracks, r.videoClips, r.videoTransitions);
    if (r.trackLanes) std::printf("%d track volume or pan lanes\n", r.trackLanes);
    return 0;
}

int cmdBench(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    double scale = 0.5;
    int frames = 120;
    bool onGpu = false;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--scale" && i + 1 < args.size()) scale = std::atof(args[++i].c_str());
        else if (args[i] == "--frames" && i + 1 < args.size()) frames = std::atoi(args[++i].c_str());
        else if (args[i] == "--gpu") onGpu = true;
    }
    // Frames as the program monitor shows them, on the CPU or the GPU.
    std::string why;
    if (onGpu && !gpu::initialize(&why)) {
        std::fprintf(stderr, "No GPU rendering: %s\n", why.c_str());
        return 1;
    }
    Project p;
    if (!load(args[0], p)) return 1;
    const Sequence& s = *p.active();
    RenderOptions o;
    o.scale = scale;
    o.gpu = onGpu;
    auto render = [&](FrameTime t) { renderProgramFrameRgba8(p, s, t, o); };  // (the viewer's 8-bit picture either way)
    frames = int(std::min<FrameTime>(frames, std::max<FrameTime>(1, s.duration())));
    render(0);  // warm up decoders
    gpu::resetStats();
    auto t0 = std::chrono::steady_clock::now();
    for (int f = 0; f < frames; ++f) render(f);
    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%d frames at %dx%d in %.2f s: %.1f fps (%.1f ms/frame), sequence rate %.2f fps\n", frames,
                int(s.width * scale), int(s.height * scale), sec, frames / sec, sec * 1000 / frames, s.fpsValue());
    if (onGpu) {
        const gpu::Stats st = gpu::stats();
        std::printf("GPU (%s): %ld frames drawn there, %ld on the CPU; layers %ld from the source, %ld made on the CPU%s%s\n",
                    gpu::deviceName().c_str(), st.gpuFrames, st.cpuFrames, st.gpuLayers, st.cpuLayers,
                    st.lastFallback.empty() ? "" : "; last fallback: ", st.lastFallback.c_str());
        // Hardware-decoded frames: how many were copied back to memory (the copy that sharing saves), mapped from
        // the decoder's memory as they are, or copied on the GPU.
        const std::string mapped = gpu::mappedHardware();
        std::printf("Hardware frames (%s): copies per frame %.2f back to memory, %.2f on the GPU; %ld mapped without a copy%s%s\n",
                    mapped.empty() ? "none mapped on this device" : ("mapped from " + mapped).c_str(), double(st.hwReadBacks) / frames,
                    double(st.hwGpuCopies) / frames, st.hwMapped - st.hwGpuCopies, st.lastHwFallback.empty() ? "" : "; last copied back: ",
                    st.lastHwFallback.c_str());
    }
    return 0;
}

// The hardware self-test (render/SelfTest.h): the report printed and written to a file.
int cmdSelftest(const std::vector<std::string>& args) {
    selftest::Options o;
    o.click = false;  // (a click is heard on whatever the output is: sent only when asked)
    std::string out = "montage-selftest.txt";
    // The audio device chosen in the app's Monitoring panel, unless one is named here.
    {
        const QSettings st(QSettings::defaultFormat(), QSettings::UserScope, QStringLiteral("Montage"), QStringLiteral("Montage"));
        const QJsonObject saved = QJsonDocument::fromJson(st.value("monitoring/device").toString().toUtf8()).object();
        if (!saved.isEmpty()) o.device = audiodev::DeviceSettings::fromJson(saved);
    }
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "-o") out = next();
        else if (a == "--size") {
            if (std::sscanf(next().c_str(), "%dx%d", &o.width, &o.height) != 2 || o.width < 16 || o.height < 16) return usage();
            o.width &= ~1, o.height &= ~1;
        } else if (a == "--fps") {
            if (!parseFps(next(), o.fps)) return usage();
        } else if (a == "--seconds") o.seconds = std::clamp(std::atof(next().c_str()), 0.2, 60.0);
        else if (a == "--codecs") {
            o.codecs.clear();
            std::stringstream list(next());
            for (std::string c; std::getline(list, c, ',');)
                if (!c.empty()) o.codecs.push_back(c);
        } else if (a == "--gpu") o.gpu = true;
        else if (a == "--no-playback") o.playback = false;
        else if (a == "--no-audio") o.audio = false;
        else if (a == "--click") o.click = true;
        else if (a == "--loop") {
            if (std::sscanf(next().c_str(), "%d:%d", &o.loopOutput, &o.loopInput) != 2 || o.loopOutput < 1 || o.loopInput < 1) return usage();
            --o.loopOutput, --o.loopInput;
        }
        else if (a == "--no-controls") o.controls = false;
        else if (a == "--audio-host") {
            const auto h = audiodev::hostFromId(next());
            if (!h) return usage();
            o.device = audiodev::DeviceSettings{};
            o.device.host = *h;
        } else if (a == "--audio-device") o.device.output = o.device.input = next();
        else if (a == "--buffer") o.device.bufferFrames = audiodev::clampBuffer(std::atoi(next().c_str()));
        else if (a == "--deck") o.decks.push_back(next());
        else if (a == "--tangent-port") o.tangentPort = std::atoi(next().c_str());
        else return usage();
    }
    std::string why;
    if (o.gpu && !gpu::initialize(&why)) {
        std::fprintf(stderr, "No GPU rendering: %s\n", why.c_str());
        return 1;
    }
    std::signal(SIGINT, [](int) { gCancel = true; });
    const selftest::Report r = selftest::run(
        o,
        [](const std::string& step, double f) {
            std::fprintf(stderr, "\r%-60.60s %3.0f%%", step.c_str(), f * 100);
            std::fflush(stderr);
        },
        &gCancel);
    std::fprintf(stderr, "\n");
    std::printf("%s", r.text().c_str());
    if (!r.write(out, &why)) {
        std::fprintf(stderr, "error: %s\n", why.c_str());
        return 1;
    }
    std::printf("\nReport written to %s\n", out.c_str());
    return r.cancelled ? 130 : 0;
}

// 4K real-time budgets (render/PerfBudget.h): measured and recorded for this computer, or checked against what was.
int cmdBudget(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    const std::string action = args[0];
    if (action != "record" && action != "check" && action != "show") return usage();
    budget::Options o;
    std::string file = budget::defaultFile();
    double margin = 0.25;
    int repeats = 3;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--file") file = next();
        else if (a == "--size") {
            if (std::sscanf(next().c_str(), "%dx%d", &o.width, &o.height) != 2 || o.width < 16 || o.height < 16) return usage();
            o.width &= ~1, o.height &= ~1;
        } else if (a == "--fps") {
            if (!parseFps(next(), o.fps)) return usage();
        } else if (a == "--frames") o.frames = std::clamp(std::atoi(next().c_str()), 1, 1000);
        else if (a == "--source") o.source = next();
        else if (a == "--output") o.output = next();
        else if (a == "--gpu") o.gpu = true;
        else if (a == "--margin") margin = std::clamp(std::atof(next().c_str()), 0.0, 1000.0) / 100;
        else if (a == "--repeats") repeats = std::clamp(std::atoi(next().c_str()), 1, 20);
        else if (a == "--no-playback") o.playback = false;
        else if (a == "--no-render") o.render = false;
        else if (a == "--sound") o.sound = true;
        else if (a == "--folder") o.folder = next();
        else return usage();
    }
    std::string why;
    if (o.gpu && !gpu::initialize(&why)) {
        std::fprintf(stderr, "No GPU rendering: %s\n", why.c_str());
        return 2;
    }
    const std::string machine = budget::machineKey(o.gpu);
    std::signal(SIGINT, [](int) { gCancel = true; });
    const auto progress = [](const std::string& step, double f) {
        std::fprintf(stderr, "\r%-60.60s %3.0f%%", step.c_str(), f * 100);
        std::fflush(stderr);
    };
    if (action == "show") {
        const auto b = budget::recorded(file, machine, &why);
        if (!b) {
            std::fprintf(stderr, "%s\n", why.c_str());
            return 2;
        }
        std::printf("Budget for %s, recorded %s (Montage %s):\n%s", machine.c_str(), b->recorded.c_str(), b->version.c_str(), b->text().c_str());
        return 0;
    }
    if (action == "record") {
        const budget::Budget b = budget::measure(o, progress, &gCancel, &why);
        std::fprintf(stderr, "\n");
        if (b.runs.empty()) {
            std::fprintf(stderr, "error: %s\n", why.c_str());
            return gCancel ? 130 : 2;
        }
        if (!budget::record(file, b, &why)) {
            std::fprintf(stderr, "error: %s\n", why.c_str());
            return 2;
        }
        std::printf("%sRecorded as the budget for %s in %s\n", b.text().c_str(), machine.c_str(), file.c_str());
        return 0;
    }
    const auto b = budget::recorded(file, machine, &why);
    if (!b) {
        std::fprintf(stderr, "%s (run montage-cli budget record first)\n", why.c_str());
        return 2;
    }
    const budget::Verdict v = budget::measureAndCheck(*b, o, repeats, margin, progress, &gCancel, &why);
    std::fprintf(stderr, "\n");
    std::printf("%s", v.text().c_str());
    if (gCancel) return 130;
    return v.passed ? 0 : v.comparable ? 1 : 2;
}

int cmdModels() {
#ifdef MONTAGE_WITH_WHISPER
    std::printf("Speech models (folder: %s)\n", whisperModelsDirectory().c_str());
    for (const auto& m : whisperModels())
        std::printf("  %-22s %6.0f MB  %-10s %s\n", m.name.c_str(), double(m.bytes) / 1e6,
                    whisperModelPath(m.name).empty() ? "" : "downloaded", m.label.c_str());
    std::printf("\nDownload a model into the folder from %s\n", whisperModelUrl("<name>").c_str());
#else
    std::printf("Speech models: this build has no speech recognition (MONTAGE_WITH_WHISPER=OFF)\n");
#endif
    std::printf("\nObject model (EdgeTAM, for object masks; folder: %s)\n", objectModel().directory().c_str());
    if (!segmenterAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.0f MB  %-10s ONNX Runtime %s\n", objectModel().id.c_str(), double(objectModel().bytes()) / 1e6,
                    objectModel().installed() ? "downloaded" : "", segmenterRuntimeVersion().c_str());
    std::printf("\nSound search model (CLAP, for What's Heard; folder: %s)\n", soundModel().directory().c_str());
    if (!soundSearchAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.0f MB  %s\n", soundModel().id.c_str(), double(soundModel().bytes()) / 1e6, soundModel().installed() ? "downloaded" : "");
    std::printf("\nPicture description model (Florence-2 large, for Describe Shots and audio description drafts; folder: %s)\n",
                describeModel().directory().c_str());
    if (!describeAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.0f MB  %s\n", describeModel().id.c_str(), double(describeModel().bytes()) / 1e6, describeModel().installed() ? "downloaded" : "");
    std::printf("\nLanguage model (Granite 4.0 Micro, for chapters, summaries and notes; folder: %s)\n", languageModel().directory().c_str());
    if (!languageModelAvailable()) std::printf("  unavailable: this build has no llama.cpp\n");
    else
        std::printf("  %-22s %6.0f MB  %s\n", languageModel().id.c_str(), double(languageModel().bytes()) / 1e6, languageModel().installed() ? "downloaded" : "");
    std::printf("\nVisual search model (CLIP ViT-B/32, for Find Shots; folder: %s)\n", visualModel().directory().c_str());
    std::printf("  %-22s %6.0f MB  %s\n", visualModel().id.c_str(), double(visualModel().bytes()) / 1e6,
                visualModel().installed() ? "downloaded" : "");
    std::printf("\nSpeaker model (pyannote segmentation + CAM++, for speaker labels; folder: %s)\n", speakerModel().directory().c_str());
    if (!diarizerAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.0f MB  %s\n", speakerModel().id.c_str(), double(speakerModel().bytes()) / 1e6,
                    speakerModel().installed() ? "downloaded" : "");
    std::printf("\nTranslation models (Opus-MT, CC-BY-4.0; one per direction, through English otherwise):\n");
    if (!translatorAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        for (const auto& l : translationLanguages()) {
            if (l.code == "en") continue;
            for (const auto& [a, b] : {std::pair{l.code, std::string("en")}, std::pair{std::string("en"), l.code}})
                if (const ModelPack* m = translationModel(a, b))
                    std::printf("  %-22s %6.0f MB  %s\n", m->id.c_str(), double(m->bytes()) / 1e6, m->installed() ? "downloaded" : "");
        }
    std::printf("\nSpeech enhancement model (DeepFilterNet3, for Enhance Speech; folder: %s)\n", speechModel().directory().c_str());
    if (!speechEnhancerAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.0f MB  %s\n", speechModel().id.c_str(), double(speechModel().bytes()) / 1e6,
                    speechModel().installed() ? "downloaded" : "");
    std::printf("\nSpeech bandwidth models (AP-BWE, the authors' checkpoints, for Bandwidth Extension; each clip downloads the ones "
                "its cut-off needs)\n");
    if (!bandwidthExtensionAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        for (const BweCheckpoint& c : bweCheckpoints())
            std::printf("  %-22s %6.0f MB  %s\n", bweModel(c).id.c_str(), double(bweModel(c).bytes()) / 1e6, bweModel(c).installed() ? "downloaded" : "");
    std::printf("\nSuper Scale model (Real-ESRGAN general x4v3; folder: %s)\n", upscaleModel().directory().c_str());
    if (!upscalerAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", upscaleModel().id.c_str(), double(upscaleModel().bytes()) / 1e6,
                    upscaleModel().installed() ? "downloaded" : "");
    std::printf("\nMotion Deblur model (NAFNet GoPro; folder: %s)\n", deblurModel().directory().c_str());
    if (!deblurAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", deblurModel().id.c_str(), double(deblurModel().bytes()) / 1e6,
                    deblurModel().installed() ? "downloaded" : "");
    std::printf("\nFace models (YuNet and SFace, for Find People; folder: %s)\n", faceModel().directory().c_str());
    if (!faceSearchAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", faceModel().id.c_str(), double(faceModel().bytes()) / 1e6,
                    faceModel().installed() ? "downloaded" : "");
    std::printf("\nFace mesh model (MediaPipe Face Mesh V2, for Face Shape and Look at Lens; folder: %s)\n",
                faceMeshModel().directory().c_str());
    if (!faceMeshAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", "face mesh", double(faceMeshModel().bytes()) / 1e6,
                    faceMeshModel().installed() ? "downloaded" : "");
    std::printf("\nDepth model (Depth Anything V2 Small, for depth effects; folder: %s)\n", depthModel().directory().c_str());
    if (!depthAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", depthModel().id.c_str(), double(depthModel().bytes()) / 1e6,
                    depthModel().installed() ? "downloaded" : "");
    std::printf("\nVideo depth model (Video Depth Anything Small, the authors' release, for steady depth on video and Follow Focus; "
                "folder: %s)\n",
                videoDepthModel().directory().c_str());
    if (!videoDepthAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", videoDepthModel().id.c_str(), double(videoDepthModel().bytes()) / 1e6,
                    videoDepthModel().installed() ? "downloaded" : "");
    std::printf("\nStem separation models (Spleeter for music, Bandit v2 for dialogue, music and effects in each language and "
                "Conv-TasNet for two speakers, the authors' releases, for Separate Stems; folder: %s)\n",
                utf8Of(utf8Path(stemModel(4).directory()).parent_path()).c_str());
    if (!stemSeparationAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else {
        std::vector<int> separations = {2, 4, 5};
        for (const std::string& language : dmeLanguages()) separations.push_back(dmeStems(language));
        separations.push_back(kSpeakerStems);
        for (const int n : separations)
            std::printf("  %-26s %6.1f MB  %-10s  %s\n", stemModel(n).id.c_str(), double(stemModel(n).bytes()) / 1e6,
                        stemModel(n).installed() ? "downloaded" : "", modelLicenceName(stemModel(n).licence).c_str());
    }
    std::printf("\nRIFE 4.26 (the authors' release, for AI slow-motion frames; folder: %s)\n", rifeModel().directory().c_str());
    if (!rifeAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", rifeModel().id.c_str(), double(rifeModel().bytes()) / 1e6,
                    rifeModel().installed() ? "downloaded" : "");
    std::printf("\nPeople model (MODNet, for Remove Background and People masks; folder: %s)\n", mattingModel().directory().c_str());
    if (!mattingAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", mattingModel().id.c_str(), double(mattingModel().bytes()) / 1e6,
                    mattingModel().installed() ? "downloaded" : "");
    std::printf("\nObject removal model (LaMa, for Object Removal; folder: %s)\n", inpaintModel().directory().c_str());
    if (!inpaintAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", inpaintModel().id.c_str(), double(inpaintModel().bytes()) / 1e6,
                    inpaintModel().installed() ? "downloaded" : "");
    std::printf("\nSpeech model (Kokoro-82M with misaki's dictionaries, for voiceovers from text; folder: %s)\n", ttsModel().directory().c_str());
    if (!ttsAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", ttsModel().id.c_str(), double(ttsModel().bytes()) / 1e6, ttsModel().installed() ? "downloaded" : "");
    std::printf("\nVoice cloning model (Chatterbox Multilingual, for speech in a cloned voice; folder: %s)\n", voiceCloneModel().directory().c_str());
    if (!voiceCloneAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.0f MB  %s\n", voiceCloneModel().id.c_str(), double(voiceCloneModel().bytes()) / 1e6,
                    voiceCloneModel().installed() ? "downloaded" : "");
    std::printf("\nSpeech search model (multi-qa-MiniLM, for finding what is said by meaning; folder: %s)\n", sentenceModel().directory().c_str());
    if (!speechSearchAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", sentenceModel().id.c_str(), double(sentenceModel().bytes()) / 1e6,
                    sentenceModel().installed() ? "downloaded" : "");
    std::printf("\nText reading model (PP-OCR, for burned-in subtitles and slates; folder: %s)\n", ocrModel().directory().c_str());
    if (!ocrAvailable()) std::printf("  unavailable: this build has no ONNX Runtime\n");
    else
        std::printf("  %-22s %6.1f MB  %s\n", ocrModel().id.c_str(), double(ocrModel().bytes()) / 1e6, ocrModel().installed() ? "downloaded" : "");
    return 0;
}

int cmdUpscale(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string out;
    int factor = 2;
    double strength = 1;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--factor" && i + 1 < args.size()) factor = std::atoi(args[++i].c_str());
        else if (args[i] == "--strength" && i + 1 < args.size()) strength = std::atof(args[++i].c_str());
        else return usage();
    }
    if (out.empty() || factor < 2 || factor > 4) return usage();
    std::signal(SIGINT, [](int) { gCancel = true; });
    std::string err;
    const bool ok = createSuperScaled(
        args[0], out, factor, std::clamp(strength, 0.0, 1.0),
        [](double f) {
            std::fprintf(stderr, "\rSuper Scale... %5.1f%%", f * 100.0);
            std::fflush(stderr);
        },
        &gCancel, &err);
    std::fprintf(stderr, "\n");
    if (!ok) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Wrote %s\n", out.c_str());
    return 0;
}

#ifdef MONTAGE_WITH_WHISPER
int cmdTranscribe(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    TranscribeOptions opts;
    opts.model = "base.en";
    std::string srt, vtt, json, txt;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--model") opts.model = next();
        else if (a == "--language") opts.language = next();
        else if (a == "--translate") opts.translate = true;
        else if (a == "--threads") opts.threads = std::atoi(next().c_str());
        else if (a == "--speakers") {
            // Optional count: --speakers 2; plain --speakers finds out.
            opts.speakers = true;
            if (i + 1 < args.size() && !args[i + 1].empty() && std::isdigit(static_cast<unsigned char>(args[i + 1][0])))
                opts.speakerCount = std::atoi(next().c_str());
        }
        else if (a == "--srt") srt = next();
        else if (a == "--vtt") vtt = next();
        else if (a == "--json") json = next();
        else if (a == "--txt") txt = next();
        else return usage();
    }
    if (whisperModelPath(opts.model).empty()) {
        std::fprintf(stderr, "error: speech model \"%s\" is not downloaded.\nDownload %s into %s\n", opts.model.c_str(),
                     whisperModelUrl(opts.model).c_str(), whisperModelsDirectory().c_str());
        return 1;
    }
    std::signal(SIGINT, [](int) { gCancel = true; });
    Transcript t;
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    bool ok = transcribeMedia(args[0], opts, t, [](double f) {
        std::fprintf(stderr, "\rTranscribing... %5.1f%%", f * 100.0);
        std::fflush(stderr);
    }, &gCancel, &err);
    std::fprintf(stderr, "\n");
    if (!ok) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::fprintf(stderr, "%zu words, language %s, %.1f s\n", t.wordCount(), t.language.c_str(),
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    bool wrote = false, failed = false;
    auto out = [&](const std::string& path, const char* format) {
        if (path.empty()) return;
        wrote = true;
        failed |= !writeFile(path, transcriptAs(t, format));
    };
    out(srt, "srt");
    out(vtt, "vtt");
    out(json, "json");
    out(txt, "txt");
    if (!wrote) std::printf("%s\n", t.text().c_str());
    return failed ? 1 : 0;
}
#endif

int cmdCaptions(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string out, import, model;
    bool generate = false, save = false;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--transcribe" && i + 1 < args.size()) model = args[++i], generate = true;
        else if (args[i] == "--import" && i + 1 < args.size()) import = args[++i];
        else if (args[i] == "--generate") generate = true;
        else if (args[i] == "--save") save = true;
        else return usage();
    }
    Project p;
    if (!load(args[0], p)) return 1;
    Sequence& s = *p.active();
    auto addTrack = [&](std::vector<Caption> caps, const std::string& name) {
        CaptionTrack t;
        t.id = p.newId();
        t.name = name;
        t.captions = std::move(caps);
        s.captionTracks.insert(s.captionTracks.begin(), std::move(t));
    };
    if (!model.empty()) {
#ifdef MONTAGE_WITH_WHISPER
        // Transcribe the media the sequence uses that has sound and no transcript yet.
        std::signal(SIGINT, [](int) { gCancel = true; });
        TranscribeOptions opts;
        opts.model = model;
        for (auto& m : p.media) {
            bool used = false;
            for (const auto* list : {&s.audioTracks, &s.videoTracks})
                for (const auto& tr : *list)
                    for (const auto& c : tr.clips) used |= c.mediaId == m.id;
            if (!used || !m.hasAudio || m.path.empty() || m.transcript) continue;
            auto t = std::make_shared<Transcript>();
            std::string err;
            std::fprintf(stderr, "Transcribing %s...\n", m.name.c_str());
            if (!transcribeMedia(m.path, opts, *t, {}, &gCancel, &err)) {
                std::fprintf(stderr, "error: %s: %s\n", m.name.c_str(), err.c_str());
                return 1;
            }
            m.transcript = t;
        }
#else
        std::fprintf(stderr, "error: this build has no speech recognition\n");
        return 1;
#endif
    }
    if (generate) {
        auto caps = captionsFromTranscripts(p, s);
        if (caps.empty()) {
            std::fprintf(stderr, "error: no transcribed speech in the sequence (transcribe the media in the app first)\n");
            return 1;
        }
        std::fprintf(stderr, "%zu captions from transcripts\n", caps.size());
        addTrack(std::move(caps), "Subtitles");
    }
    if (!import.empty()) {
        FILE* f = openUtf8(import, "rb");
        if (!f) {
            std::fprintf(stderr, "error: cannot read %s\n", import.c_str());
            return 1;
        }
        std::string text;
        char buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
        std::fclose(f);
        std::vector<Caption> caps;
        std::string err;
        if (!parseSubtitles(text, s.fps, caps, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        // (composed, as Qt names a file in the app: macOS hands a program its arguments decomposed, "i" and a
        // combining accent, and the track would otherwise not match the same name typed or imported in the app)
        addTrack(std::move(caps),
                 QString::fromStdString(utf8Of(utf8Path(import).stem())).normalized(QString::NormalizationForm_C).toStdString());
    }
    const CaptionTrack* t = captionTrackFor(s);
    if (!t && !s.captionTracks.empty()) t = &s.captionTracks.front();
    if (!t) {
        std::fprintf(stderr, "error: the sequence has no captions\n");
        return 1;
    }
    if (save) {
        std::string err;
        if (!saveProject(p, utf8Of(std::filesystem::absolute(utf8Path(args[0]))), &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        std::printf("Saved %s\n", args[0].c_str());
    }
    const std::string ext = std::filesystem::path(out).extension().string();
    const std::string text = exportCaptions(*t, s, captionFormatKnown(ext) ? ext : ".srt");
    if (out.empty()) {
        if (!save) std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }
    return writeFile(out, text) ? 0 : 1;
}

// Translates a subtitle file, keeping its timings.
int cmdTranslate(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string from = "en", to, out;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--to" && i + 1 < args.size()) to = args[++i];
        else if (args[i] == "--from" && i + 1 < args.size()) from = args[++i];
        else if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else return usage();
    }
    if (to.empty()) return usage();
    const auto route = translationRoute(from, to);
    if (route.empty()) {
        std::fprintf(stderr, "error: no translation from %s to %s (see `montage-cli models`)\n", from.c_str(), to.c_str());
        return 1;
    }
    for (const ModelPack* pack : route)
        if (!pack->installed()) {
            std::fprintf(stderr, "error: the %s is not downloaded (%.0f MB, into %s); translate once in the app to fetch it\n",
                         pack->title.c_str(), double(pack->bytes()) / 1e6, pack->directory().c_str());
            return 1;
        }
    std::string text;
    {
        FILE* f = openUtf8(args[0], "rb");
        if (!f) {
            std::fprintf(stderr, "error: cannot read %s\n", args[0].c_str());
            return 1;
        }
        char buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
        std::fclose(f);
    }
    const Rational ms{1000, 1};  // millisecond "frames" keep the times exact
    CaptionTrack t;
    std::string err;
    if (!parseSubtitles(text, ms, t.captions, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::signal(SIGINT, [](int) { gCancel = true; });
    std::vector<std::string> translated;
    if (!translateTexts(captionTexts(t), from, to, translated, {}, &gCancel, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    const CaptionTrack done = translatedTrack(t, translated, 1, to, translationLanguageName(to));
    const bool vtt = std::filesystem::path(out.empty() ? args[0] : out).extension() == ".vtt";
    const std::string result = vtt ? captionsToVtt(done.captions, ms) : captionsToSrt(done.captions, ms);
    if (out.empty()) {
        std::fwrite(result.data(), 1, result.size(), stdout);
        return 0;
    }
    return writeFile(out, result) ? 0 : 1;
}

// Fills a translation of Montage's interface with Opus-MT drafts, still marked unfinished for review.
int cmdDraftInterface(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string to, out = args[0];
    int limit = 0;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--to" && i + 1 < args.size()) to = args[++i];
        else if (args[i] == "--limit" && i + 1 < args.size()) limit = std::atoi(args[++i].c_str());
        else if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else return usage();
    }
    if (to.empty()) {  // from the file's name: montage_de.ts, montage_pt_BR.ts
        const std::string stem = utf8Of(utf8Path(args[0]).stem());
        if (stem.rfind("montage_", 0) == 0) to = stem.substr(8, 2);
    }
    const auto route = translationRoute("en", to);
    if (to.empty() || route.empty()) {
        std::fprintf(stderr, "error: no translation from English to %s (see `montage-cli models`)\n", to.empty() ? "?" : to.c_str());
        return 1;
    }
    for (const ModelPack* pack : route)
        if (!pack->installed()) {
            std::fprintf(stderr, "error: the %s is not downloaded (%.0f MB, into %s); translate once in the app to fetch it\n",
                         pack->title.c_str(), double(pack->bytes()) / 1e6, pack->directory().c_str());
            return 1;
        }
    std::string ts;
    {
        std::ifstream f(utf8Path(args[0]), std::ios::binary);
        if (!f) {
            std::fprintf(stderr, "error: cannot read %s\n", args[0].c_str());
            return 1;
        }
        ts.assign(std::istreambuf_iterator<char>(f), {});
    }
    std::signal(SIGINT, [](int) { gCancel = true; });
    std::string result, err;
    InterfaceDraftStats st;
    auto run = [&](const std::vector<std::string>& in, std::vector<std::string>& drafts) {
        return translateTexts(in, "en", to, drafts, [](double p) { std::fprintf(stderr, "\r%3.0f %%", p * 100); }, &gCancel, &err);
    };
    if (!draftInterfaceTranslation(ts, run, result, &st, limit, &err)) {
        std::fprintf(stderr, "\nerror: %s\n", err.c_str());
        return 1;
    }
    std::fprintf(stderr, "\r%d texts: %d drafted now, %d drafts already, %d finished, %d left to the translator\n", st.messages, st.drafted,
                 st.existing, st.finished, st.skipped);
    return writeFile(out, result) ? 0 : 1;
}

static bool readText(const std::string& path, std::string& text) {
    std::ifstream f(utf8Path(path), std::ios::binary);
    if (!f) {
        std::fprintf(stderr, "error: cannot read %s\n", path.c_str());
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

// The table of the interface's main words (translations/main-words.csv) put into .ts files, or with --check only
// compared with them. Fails when a row cannot be used and, with --check, when a file differs from the table.
int cmdApplyMainWords(const std::vector<std::string>& args) {
    std::vector<std::string> files;
    bool check = false;
    for (const std::string& a : args)
        if (a == "--check") check = true;
        else files.push_back(a);
    if (files.size() < 2) return usage();
    std::string table;
    if (!readText(files[0], table)) return 1;
    size_t failing = 0;
    for (size_t i = 1; i < files.size(); ++i) {
        const char* file = files[i].c_str();
        std::string ts, result, err;
        if (!readText(files[i], ts)) return 1;
        MainWordsStats st;
        if (!applyMainWords(ts, table, result, &st, &err)) {
            std::fprintf(stderr, "error: %s: %s\n", file, err.c_str());
            return 1;
        }
        if (!st.language) {
            std::printf("%s: the table has no column for this language\n", file);
            continue;
        }
        for (const std::string& p : st.problems) std::printf("%s: not used: %s\n", file, p.c_str());
        for (const std::string& c : st.checked) std::printf("%s: a speaker chose otherwise: %s\n", file, c.c_str());
        std::printf("%s: %d rows for %d texts, %d %s\n", file, st.rows, st.texts, st.written, check ? "differ from the table" : "written");
        failing += st.problems.size() + (check ? size_t(st.written) : 0);
        if (!check && result != ts && !writeFile(files[i], result)) return 1;
    }
    return failing ? 1 : 0;
}

// Qt Linguist's checks of each translated text in .ts files; --fix puts the drafts right where it can (and takes out
// those it cannot). Fails while a text fails a check.
int cmdCheckInterface(const std::vector<std::string>& args) {
    std::vector<std::string> files;
    bool fix = false;
    for (const std::string& a : args)
        if (a == "--fix") fix = true;
        else files.push_back(a);
    if (files.empty()) return usage();
    int failing = 0;
    for (const std::string& file : files) {
        std::string ts;
        if (!readText(file, ts)) return 1;
        if (fix) {
            std::string fixed, err;
            InterfaceRepairStats st;
            if (!repairInterfaceDrafts(ts, fixed, &st, &err)) {
                std::fprintf(stderr, "error: %s: %s\n", file.c_str(), err.c_str());
                return 1;
            }
            if (fixed != ts && !writeFile(file, fixed)) return 1;
            std::printf("%s: %d drafts put right, %d taken out\n", file.c_str(), st.repaired, st.cleared);
            ts = fixed;
        }
        const auto issues = checkInterfaceTranslation(ts);
        for (const InterfaceIssue& i : issues)
            std::printf("%s: %s%s | %s%s: %s\n", file.c_str(), i.finished ? "" : "(draft) ", i.context.c_str(), i.source.c_str(),
                        i.form >= 0 ? (" [form " + std::to_string(i.form + 1) + "]").c_str() : "", i.problem.c_str());
        std::printf("%s: %zu problems\n", file.c_str(), issues.size());
        failing += int(issues.size());
    }
    return failing ? 1 : 0;
}

// A review sheet (CSV) of a translation's unfinished texts, or --all of them, for a speaker of the language.
int cmdInterfaceReview(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string out;
    bool all = false;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--all") all = true;
        else if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else return usage();
    }
    std::string ts;
    if (!readText(args[0], ts)) return 1;
    const std::string sheet = interfaceReviewSheet(ts, all);
    if (out.empty()) {
        std::fwrite(sheet.data(), 1, sheet.size(), stdout);
        return 0;
    }
    return writeFile(out, sheet) ? 0 : 1;
}

// A filled-in review sheet applied to the translation: corrections and approvals marked finished, notes kept as the
// translator's comments; what could not be applied is listed, and the command then fails.
int cmdApplyInterfaceReview(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    std::string out = args[0];
    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else return usage();
    }
    std::string ts, sheet, result, err;
    if (!readText(args[0], ts) || !readText(args[1], sheet)) return 1;
    InterfaceReviewStats st;
    if (!applyInterfaceReview(ts, sheet, result, &st, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    for (const std::string& r : st.rejected) std::fprintf(stderr, "not applied: %s\n", r.c_str());
    std::fprintf(stderr, "%d rows: %d texts finished (%d corrected), %d drafts taken out, %d notes, %zu not applied\n", st.rows, st.finished,
                 st.corrected, st.cleared, st.notes, st.rejected.size());
    if (!writeFile(out, result)) return 1;
    return st.rejected.empty() ? 0 : 1;
}

int cmdInterfaceTexts(const std::vector<std::string>& args) {
    std::string out;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else return usage();
    }
    const std::string source = engineInterfaceTextsSource(engineInterfaceTexts());
    if (out.empty()) {
        std::fputs(source.c_str(), stdout);
        return 0;
    }
    return writeFile(out, source) ? 0 : 1;
}

// Finds shots by description, indexing the project's videos first (and saving the index).
int cmdShots(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    size_t max = 10;
    for (size_t i = 2; i < args.size(); ++i)
        if (args[i] == "--max" && i + 1 < args.size()) max = size_t(std::max(1, std::atoi(args[++i].c_str())));
        else return usage();
    Project p;
    if (!load(args[0], p)) return 1;
    std::string err;
    bool changed = false;
    for (MediaItem& m : p.media) {
        if (m.kind != MediaKind::Video || !m.hasVideo || m.path.empty() || (m.visual && !m.visual->samples.empty())) continue;
        VisualIndex v;
        const bool ok = indexVideo(
            m.path, m.duration, v, 0,
            [&](double f) {
                std::fprintf(stderr, "\rIndexing %s... %5.1f%%", m.name.c_str(), f * 100);
                std::fflush(stderr);
            },
            nullptr, &err);
        std::fprintf(stderr, "\n");
        if (!ok) {
            std::fprintf(stderr, "error: %s: %s\n", m.name.c_str(), err.c_str());
            return 1;
        }
        m.visual = std::make_shared<const VisualIndex>(std::move(v));
        changed = true;
    }
    if (changed && !saveProject(p, args[0], &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    auto clip = ClipModel::load(&err);
    const std::vector<float> q = clip ? clip->text(args[1], &err) : std::vector<float>{};
    if (q.empty()) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    for (const ShotMatch& h : findShots(p, q, max))
        if (const MediaItem* m = p.findMedia(h.media))
            std::printf("%.3f  %-30s %8.2f - %8.2f s\n", double(h.score), m->name.c_str(), h.start, h.end);
    return 0;
}

// Finds sounds by description, indexing the project's recordings first (and saving the index).
int cmdSounds(const std::vector<std::string>& args) {
    if (args.size() < 2) return usage();
    size_t max = 10;
    for (size_t i = 2; i < args.size(); ++i)
        if (args[i] == "--max" && i + 1 < args.size()) max = size_t(std::max(1, std::atoi(args[++i].c_str())));
        else return usage();
    Project p;
    if (!load(args[0], p)) return 1;
    std::string err;
    bool changed = false;
    for (MediaItem& m : p.media) {
        if (!m.hasAudio || m.path.empty() || m.subclipOf || (m.sounds && !m.sounds->samples.empty())) continue;
        VisualIndex v;
        const bool ok = indexSound(
            m.path, m.duration, v, 0,
            [&](double f) {
                std::fprintf(stderr, "\rListening to %s... %5.1f%%", m.name.c_str(), f * 100);
                std::fflush(stderr);
            },
            nullptr, &err);
        std::fprintf(stderr, "\n");
        if (!ok) {  // (offline or unreadable: the rest are still searched)
            std::fprintf(stderr, "warning: %s: %s\n", m.name.c_str(), err.c_str());
            continue;
        }
        m.sounds = std::make_shared<const VisualIndex>(std::move(v));
        changed = true;
    }
    if (changed && !saveProject(p, args[0], &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    auto model = SoundModel::load(&err);
    const std::vector<float> q = model ? model->text(args[1], &err) : std::vector<float>{};
    if (q.empty()) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    for (const ShotMatch& h : findSounds(p, q, max))
        if (const MediaItem* m = p.findMedia(h.media))
            std::printf("%.3f  %-30s %8.2f - %8.2f s\n", double(h.score), m->name.c_str(), h.start, h.end);
    return 0;
}

// Separates a file's sound into stems, one WAV each beside it (or in -o folder).
int cmdStems(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    int stems = 4;
    double from = 0, to = 0;
    std::string folder, language = "eng";
    for (size_t i = 1; i < args.size(); ++i)
        if (args[i] == "--stems" && i + 1 < args.size()) {
            const std::string v = args[++i];
            stems = v == "speakers" ? kSpeakerStems : std::atoi(v.c_str());
            if (stems > 5 && v != "speakers") stems = 0;
        } else if (args[i] == "--language" && i + 1 < args.size()) language = args[++i];
        else if (args[i] == "--from" && i + 1 < args.size()) from = std::atof(args[++i].c_str());
        else if (args[i] == "--to" && i + 1 < args.size()) to = std::atof(args[++i].c_str());
        else if (args[i] == "-o" && i + 1 < args.size()) folder = args[++i];
        else return usage();
    if (stems == 3 && !(stems = dmeStems(language))) {
        std::fprintf(stderr, "error: --language is eng, multi, deu, fra, spa, cmn or fao\n");
        return 1;
    }
    if (stemNames(stems).empty()) {
        std::fprintf(stderr, "error: --stems is 2, 3 (dialogue, music, effects), 4, 5 or speakers\n");
        return 1;
    }
    if (!stemModel(stems).installed()) {
        std::fprintf(stderr, "error: the %s is not downloaded (scripts/fetch-models.sh, or Separate Stems in the app)\n",
                     stemModel(stems).title.c_str());
        return 1;
    }
    const std::filesystem::path in = utf8Path(args[0]);
    const std::filesystem::path dir = folder.empty() ? in.parent_path() : utf8Path(folder);
    std::error_code ec;
    if (!dir.empty()) std::filesystem::create_directories(dir, ec);
    MediaItem m;
    double end = to;
    if (end <= 0 && probeMedia(args[0], m)) end = m.duration;
    std::vector<std::string> outs;
    for (const std::string& name : stemNames(stems))
        outs.push_back(utf8Of(dir / utf8Path(utf8Of(in.stem()) + " " + stemTitle(name) + ".wav")));
    std::string err;
    const bool ok = separateStemsToFiles(
        args[0], from, end, {}, stems, outs,
        [](double f) {
            std::fprintf(stderr, "\rSeparating... %5.1f%%", f * 100);
            std::fflush(stderr);
        },
        nullptr, &err);
    std::fprintf(stderr, "\n");
    if (!ok) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    for (const std::string& o : outs) std::printf("%s\n", o.c_str());
    return 0;
}

// Lists the people in the footage, finding faces in media not looked through yet (and saving them).
int cmdPeople(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string who;
    for (size_t i = 1; i < args.size(); ++i)
        if (args[i] == "--person" && i + 1 < args.size()) who = args[++i];
        else return usage();
    Project p;
    if (!load(args[0], p)) return 1;
    if (!faceSearchAvailable()) {
        std::fprintf(stderr, "error: this build has no ONNX Runtime\n");
        return 1;
    }
    std::string err;
    bool changed = false;
    for (MediaItem& m : p.media) {
        if ((m.kind != MediaKind::Video && m.kind != MediaKind::Image) || !m.hasVideo || m.path.empty() || m.subclipOf || m.faces) continue;
        FaceIndex f;
        const bool ok = indexFaces(
            m.path, m.kind == MediaKind::Image ? 0.0 : m.duration, f, 0, 8, 32,
            [&](double x) {
                std::fprintf(stderr, "\rLooking for faces in %s... %5.1f%%", m.name.c_str(), x * 100);
                std::fflush(stderr);
            },
            nullptr, &err);
        std::fprintf(stderr, "\n");
        if (!ok) {
            std::fprintf(stderr, "error: %s: %s\n", m.name.c_str(), err.c_str());
            return 1;
        }
        m.faces = std::make_shared<const FaceIndex>(std::move(f));
        changed = true;
    }
    if (changed) {
        groupPeople(p);
        if (!saveProject(p, args[0], &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
    }
    const auto people = peopleIn(p);
    if (who.empty()) {
        for (const PersonSummary& s : people) std::printf("%4d  %-30s %d clip(s)\n", s.id, s.name.c_str(), s.media);
        if (people.empty()) std::printf("No faces found\n");
        return 0;
    }
    for (const PersonSummary& s : people) {
        if (std::to_string(s.id) != who && QString::fromStdString(s.name).compare(QString::fromStdString(who), Qt::CaseInsensitive) != 0) continue;
        for (const PersonMoment& pm : findPerson(p, s.id))
            if (const MediaItem* m = p.findMedia(pm.media)) {
                if (m->kind == MediaKind::Image) std::printf("%-30s still\n", m->name.c_str());
                else std::printf("%-30s %8.2f - %8.2f s\n", m->name.c_str(), pm.start, pm.end);
            }
        return 0;
    }
    std::fprintf(stderr, "error: no person \"%s\"\n", who.c_str());
    return 1;
}

// Speaks text into a WAV file (Kokoro), or prints its phonemes.
int cmdSpeak(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string out, voice = "af_heart";
    double speed = 1;
    bool phonemesOnly = false;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--voice" && i + 1 < args.size()) voice = args[++i];
        else if (args[i] == "--speed" && i + 1 < args.size()) speed = std::atof(args[++i].c_str());
        else if (args[i] == "--phonemes") phonemesOnly = true;
        else return usage();
    }
    std::string err;
    if (phonemesOnly) {
        const TtsVoice* v = findTtsVoice(voice);
        std::string ps;
        if (!textToPhonemes(args[0], v && v->british, ps, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        std::printf("%s\n", ps.c_str());
        return 0;
    }
    if (out.empty()) return usage();
    std::vector<float> samples;
    if (!synthesizeSpeech(args[0], voice, speed, samples, &err) || !writeSpeechWav(out, samples, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Wrote %s (%.1f s)\n", out.c_str(), double(samples.size()) / kTtsSampleRate);
    return 0;
}

// Speaks text into a WAV file in a voice cloned from a recording (Chatterbox Multilingual), with its owner's consent.
int cmdCloneSpeech(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string out, sample;
    double from = 0, to = 30, speed = 1;
    CloneOptions o;
    bool consent = false;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--voice" && i + 1 < args.size()) sample = args[++i];
        else if (args[i] == "--language" && i + 1 < args.size()) o.language = args[++i];
        else if (args[i] == "--from" && i + 1 < args.size()) from = std::atof(args[++i].c_str());
        else if (args[i] == "--to" && i + 1 < args.size()) to = std::atof(args[++i].c_str());
        else if (args[i] == "--speed" && i + 1 < args.size()) speed = std::atof(args[++i].c_str());
        else if (args[i] == "--exaggeration" && i + 1 < args.size()) o.exaggeration = std::clamp(std::atof(args[++i].c_str()), 0.25, 2.0);
        else if (args[i] == "--consent") consent = true;
        else return usage();
    }
    if (out.empty() || sample.empty()) return usage();
    if (!consent) {
        std::fprintf(stderr, "error: cloning a voice needs its owner's consent: pass --consent to confirm you have it\n");
        return 1;
    }
    const CloneLanguage* lang = findCloneLanguage(o.language);
    if (!lang) {
        std::fprintf(stderr, "error: voice cloning does not speak \"%s\"; it speaks:", o.language.c_str());
        for (const CloneLanguage& l : voiceCloneLanguages()) std::fprintf(stderr, " %s", l.code);
        std::fprintf(stderr, "\n");
        return 1;
    }
    o.language = lang->code;
    std::vector<float> voice, samples;
    std::string err;
    if (!voiceSampleFrom(sample, from, to, voice, &err) ||
        !cloneSpeechToFit(args[0], voice, kCloneSampleRate, o, speed, 0, false, samples, &err) ||
        !writeClonedSpeechWav(out, samples,
                              "Generated speech (" + std::string(lang->name) + ") in a voice cloned from " +
                                  utf8Of(utf8Path(sample).filename()) +
                                  " with Chatterbox Multilingual in Montage; the speaker's consent was confirmed.",
                              &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Wrote %s (%.1f s)\n", out.c_str(), double(samples.size()) / kCloneSampleRate);
    return 0;
}

// A file's Content Credentials.
int cmdCredentials(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    const bool json = std::find(args.begin(), args.end(), "--json") != args.end();
    CredentialSummary c;
    std::string err;
    if (!readContentCredentials(args[0], c, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    if (json) {
        std::printf("%s\n", c.json.c_str());
        return 0;
    }
    if (!c.present) {
        std::printf("No Content Credentials\n");
        return 0;
    }
    std::printf("%s\n", credentialsLabel(c).c_str());
    for (const std::string& a : c.actions) std::printf("  %s\n", a.c_str());
    for (const std::string& p : c.problems) std::printf("  problem: %s\n", p.c_str());
    return c.state == "Invalid" ? 2 : 0;
}

// Signs a file with Content Credentials, with a project's AI use and its sources' credentials.
int cmdSign(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    CredentialSigner signer;
    CredentialOptions o;
    std::string project;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--cert" && i + 1 < args.size()) signer.certificatePath = args[++i];
        else if (args[i] == "--key" && i + 1 < args.size()) signer.keyPath = args[++i];
        else if (args[i] == "--algorithm" && i + 1 < args.size()) signer.algorithm = args[++i];
        else if (args[i] == "--project" && i + 1 < args.size()) project = args[++i];
        else if (args[i] == "--allow-ai-training") o.allowAiTraining = true;
        else return usage();
    }
    if (signer.certificatePath.empty() || signer.keyPath.empty()) return usage();
    Provenance made;
    if (!project.empty()) {
        Project p;
        if (!load(project, p)) return 1;
        if (const Sequence* s = p.active()) made = sequenceProvenance(p, *s);
        o.sources = made.sources;
    }
    std::string err;
    if (!signContentCredentials(args[0], made, signer, o, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Signed %s (%zu AI uses noted)\n", args[0].c_str(), made.ai.size());
    return 0;
}

// Says speech again in a voice cloned from a recording (Chatterbox's decoder), its words and timing kept, with the
// voice's owner's consent.
int cmdConvertVoice(const std::vector<std::string>& args) {
    if (args.empty()) return usage();
    std::string out, sample;
    double from = 0, to = 0, voiceFrom = 0, voiceTo = 30;
    bool consent = false;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--voice" && i + 1 < args.size()) sample = args[++i];
        else if (args[i] == "--from" && i + 1 < args.size()) from = std::atof(args[++i].c_str());
        else if (args[i] == "--to" && i + 1 < args.size()) to = std::atof(args[++i].c_str());
        else if (args[i] == "--voice-from" && i + 1 < args.size()) voiceFrom = std::atof(args[++i].c_str());
        else if (args[i] == "--voice-to" && i + 1 < args.size()) voiceTo = std::atof(args[++i].c_str());
        else if (args[i] == "--consent") consent = true;
        else return usage();
    }
    if (out.empty() || sample.empty()) return usage();
    if (!consent) {
        std::fprintf(stderr, "error: converting speech into someone's voice needs their consent: pass --consent to confirm you have it\n");
        return 1;
    }
    std::vector<float> speech, voice, samples;
    std::string err;
    if (!voiceSoundFrom(args[0], from, to, speech, &err) || !voiceSampleFrom(sample, voiceFrom, voiceTo, voice, &err) ||
        !convertVoice(speech, kCloneSampleRate, voice, kCloneSampleRate, samples, &err) ||
        !writeClonedSpeechWav(out, samples,
                              "Speech from " + utf8Of(utf8Path(args[0]).filename()) + " converted to a voice cloned from " +
                                  utf8Of(utf8Path(sample).filename()) +
                                  " with Chatterbox in Montage; the speaker's consent was confirmed.",
                              &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::printf("Wrote %s (%.2f s)\n", out.c_str(), double(samples.size()) / kCloneSampleRate);
    return 0;
}

// A Lua or Python (.py) script on Montage's tools, on the project named by --project (the tools that take a project get it when the
// script names none); print() goes to stdout, the error to stderr.
int cmdScript(const std::vector<std::string>& args) {
    // Options before the script; everything after it is the script's ("-p 3" there is an argument).
    std::string file, project;
    QString press;
    std::vector<std::pair<QString, QString>> sets;
    QStringList rest;
    bool install = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (!file.empty()) rest << QString::fromStdString(args[i]);
        else if ((args[i] == "--project" || args[i] == "-p") && i + 1 < args.size()) project = args[++i];
        else if (args[i] == "--install-packages") install = true;
        else if (args[i] == "--press" && i + 1 < args.size()) press = QString::fromStdString(args[++i]);
        else if (args[i] == "--set" && i + 1 < args.size()) {
            const QString kv = QString::fromStdString(args[++i]);
            const qsizetype eq = kv.indexOf(QLatin1Char('='));
            if (eq <= 0) {
                std::fprintf(stderr, "error: --set takes id=value\n");
                return 2;
            }
            sets.push_back({kv.left(eq), kv.mid(eq + 1)});
        } else if (args[i] == "--" && i + 1 < args.size()) file = args[++i];
        else file = args[i];
    }
    if (file.empty()) return usage();
    if (press.isEmpty() && !sets.empty()) {
        std::fprintf(stderr, "error: --set fills a panel for --press\n");
        return 2;
    }
    if (!scriptAvailable(QString::fromStdString(file))) {
        std::fprintf(stderr, isPythonScript(QString::fromStdString(file))
                                 ? "error: no Python 3.8 or later was found (set MONTAGE_PYTHON to one)\n"
                                 : "error: this build of Montage has no Lua\n");
        return 1;
    }
    // (Read through Qt: a name beyond ASCII opens on Windows too.)
    QFile in(QString::fromStdString(file));
    if (!in.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "error: cannot read %s\n", file.c_str());
        return 1;
    }
    const std::string code = in.readAll().toStdString();
    McpServer server;
    ScriptOptions o = toolScriptOptions(server, project.empty() ? QString() : QFileInfo(QString::fromStdString(project)).absoluteFilePath());
    o.args = rest;
    o.file = QFileInfo(QString::fromStdString(file)).absoluteFilePath();
    o.print = [](const QString& line) {
        std::printf("%s\n", line.toUtf8().constData());
        std::fflush(stdout);
    };
    // Ctrl+C stops the script at its next step; a second one (a tool that takes long, a read) ends at once.
    std::signal(SIGINT, [](int) {
        if (gCancel) std::_Exit(130);
        gCancel = true;
    });
    o.stopped = [] { return gCancel.load(); };
    // A Python script's packages (its own environment) are installed only when --install-packages says so.
    o.allowInstall = [install](const QString& name, const QStringList& packages) {
        if (!install)
            std::fprintf(stderr, "%s needs packages installed in its own environment: run it again with --install-packages to allow %s\n",
                         name.toUtf8().constData(), packages.join(QStringLiteral(", ")).toUtf8().constData());
        return install;
    };
    // A panel: printed (and the script ends there), or answered as if --press's button were pressed.
    std::optional<PanelSpec> panel;
    bool pressed = false;
    if (!press.isEmpty()) {
        // (A script that turns out to have no panel must not have changed anything first.)
        auto call = o.call;
        o.call = [call, &pressed](const QString& name, const QJsonObject& args, QString* error) -> QJsonObject {
            if (!pressed) {
                *error = QStringLiteral("with --press, a script calls montage.panel before any tool");
                return {};
            }
            return call(name, args, error);
        };
    }
    o.panel = [&](const QJsonObject& description, QString* error) -> std::optional<QJsonObject> {
        std::optional<PanelSpec> spec = parsePanel(description, error);
        if (!spec) return std::nullopt;
        if (press.isEmpty()) {
            std::printf("%s", QJsonDocument(describePanel(*spec)).toJson(QJsonDocument::Indented).constData());
            std::fflush(stdout);
            return std::nullopt;
        }
        const PanelControl* button = spec->find(press);
        if (!button || button->type != QLatin1String("button")) {
            *error = QStringLiteral("the panel has no button \"%1\"").arg(press);
            return std::nullopt;
        }
        for (const auto& [id, value] : sets)
            if (!setPanelValue(*spec, id, value, error)) return std::nullopt;
        QJsonObject values = panelValues(*spec);
        values["pressed"] = press;
        panel = spec;
        pressed = true;
        return values;
    };
    o.setPanel = [&](const QJsonObject& values, QString* error) {
        if (!panel) {
            *error = QStringLiteral("call montage.panel first");
            return false;
        }
        for (auto it = values.begin(); it != values.end(); ++it) {
            if (!setPanelValue(*panel, it.key(), it.value(), error)) return false;
            const QJsonValue shown = panelValues(*panel).value(it.key());
            std::printf("panel: %s = %s\n", it.key().toUtf8().constData(),
                        shown.isString() ? shown.toString().toUtf8().constData()
                                         : QJsonDocument(QJsonArray{shown}).toJson(QJsonDocument::Compact).mid(1).chopped(1).constData());
        }
        std::fflush(stdout);
        return true;
    };
    QString err;
    if (!runScript(QString::fromUtf8(code.data(), qsizetype(code.size())), QString::fromStdString(utf8Of(utf8Path(file).filename())), o, &err)) {
        std::fprintf(stderr, "error: %s\n", err.toUtf8().constData());
        return gCancel ? 130 : 1;
    }
    if (!press.isEmpty() && !pressed) {
        std::fprintf(stderr, "error: --press: the script has no panel\n");
        return 1;
    }
    return 0;
}

int cmdPresets() {
    for (const auto& p : exportPresets())
        std::printf("%-28s .%-5s %s\n", p.name.c_str(), p.extension.c_str(), p.description.c_str());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    // The app's names, so its data folder is the app's: the models it downloaded, the DCP signing chain and the DKDMs
    // (a DCP encrypted from here can have KDMs made in the app, and the other way round).
    QGuiApplication::setApplicationName("Montage");
    QGuiApplication::setOrganizationName("Montage");
    QGuiApplication app(argc, argv);  // fonts for title rendering
    clearWideRegisters();  // (for the threads started from here)
    // (Qt takes the C library's locale from the environment; numbers in files must not follow it, as in the app.)
    std::setlocale(LC_NUMERIC, "C");
    initInference();  // (the provider libraries and Tools › AI Models Run On, as the app has them)
#ifdef Q_OS_WIN
    // (argv is in the ANSI code page on Windows: the command line's own UTF-16, as the UTF-8 Montage's strings are,
    // keeps names and arguments beyond it)
    std::vector<std::string> args;
    for (const QString& a : QCoreApplication::arguments().mid(1)) args.push_back(a.toStdString());
#else
    std::vector<std::string> args(argv + 1, argv + argc);
#endif
    if (args.empty()) return usage();
    if (const auto at = std::remove(args.begin(), args.end(), "--from-newer"); at != args.end()) {
        gFromNewer = true;
        args.erase(at, args.end());
        if (args.empty()) return usage();
    }
    std::string cmd = args[0];
    args.erase(args.begin());
    if (cmd == "probe") return cmdProbe(args);
    if (cmd == "new") return cmdNew(args);
    if (cmd == "info") return cmdInfo(args);
    if (cmd == "merge") return cmdMerge(args);
    if (cmd == "render") return cmdRender(args);
    if (cmd == "encode-folder") return cmdEncodeFolder(args);
    if (cmd == "farm") return cmdFarm(args);
    if (cmd == "node") return cmdNode(args);
    if (cmd == "farm-server") return cmdFarmServer(args);
    if (cmd == "st2110") return cmdSt2110(args);
    if (cmd == "frame") return cmdFrame(args);
    if (cmd == "presets") return cmdPresets();
    if (cmd == "devices") {  // where the AI models can run (media/Inference.h)
        for (const InferenceDevice& d : inferenceDevices())
            std::printf("%-4s %s%s\n", d.kind.c_str(), d.provider.c_str(), d.vendor.empty() ? "" : (" (" + d.vendor + ")").c_str());
        std::printf("Models run: %s%s\n", inferenceModeName(inferenceMode()),
                    inferenceModeOverridden() ? " (from MONTAGE_INFERENCE)" : " (Tools > AI Models Run On; MONTAGE_INFERENCE=auto|efficient|cpu overrides it)");
        if (const std::string e = lastInferenceLibraryError(); !e.empty()) std::printf("A provider library was not taken: %s\n", e.c_str());
        std::string why;
        const int before = inferenceFallbacks();
        const bool ok = inferenceCheck(&why);
        if (!ok) std::printf("A test model: %s\n", why.c_str());
        else if (inferenceFallbacks() > before) std::printf("A test model: ran on the processor (the device would not take it: %s)\n", lastInferenceFallback().c_str());
        else std::printf("A test model: ran\n");
        return ok ? 0 : 1;
    }
    if (cmd == "colorspaces") {
        for (const auto& c : colorSpaces())
            std::printf("%-20s %s%s\n", c.id.c_str(), c.label.c_str(), c.sceneReferred ? "  (media only)" : "");
        return 0;
    }
    if (cmd == "scenes") return cmdScenes(args);
    if (cmd == "proxy") return cmdProxy(args);
    if (cmd == "loudness") return cmdLoudness(args);
    if (cmd == "upscale") return cmdUpscale(args);
    if (cmd == "bench") return cmdBench(args);
    if (cmd == "selftest") return cmdSelftest(args);
    if (cmd == "budget") return cmdBudget(args);
    if (cmd == "captions") return cmdCaptions(args);
    if (cmd == "translate") return cmdTranslate(args);
    if (cmd == "draft-interface") return cmdDraftInterface(args);
    if (cmd == "interface-texts") return cmdInterfaceTexts(args);
    if (cmd == "apply-main-words") return cmdApplyMainWords(args);
    if (cmd == "check-interface") return cmdCheckInterface(args);
    if (cmd == "interface-review") return cmdInterfaceReview(args);
    if (cmd == "apply-interface-review") return cmdApplyInterfaceReview(args);
    if (cmd == "import") return cmdImport(args);
    if (cmd == "edl" || cmd == "otio" || cmd == "xml" || cmd == "fcpxml") return cmdInterchange(args, cmd);
    if (cmd == "aaf") return cmdAaf(args);
#ifdef MONTAGE_WITH_WHISPER
    if (cmd == "transcribe") return cmdTranscribe(args);
#else
    if (cmd == "transcribe") {
        std::fprintf(stderr, "error: this build has no speech recognition (MONTAGE_WITH_WHISPER=OFF)\n");
        return 1;
    }
#endif
    if (cmd == "models") return cmdModels();
    if (cmd == "shots") return cmdShots(args);
    if (cmd == "sounds") return cmdSounds(args);
    if (cmd == "stems") return cmdStems(args);
    if (cmd == "ltc") return cmdLtc(args);
    if (cmd == "repair") return cmdRepair(args);
    if (cmd == "people") return cmdPeople(args);
    if (cmd == "speak") return cmdSpeak(args);
    if (cmd == "clone-speech") return cmdCloneSpeech(args);
    if (cmd == "convert-voice") return cmdConvertVoice(args);
    if (cmd == "credentials") return cmdCredentials(args);
    if (cmd == "sign") return cmdSign(args);
    if (cmd == "script") return cmdScript(args);
    if (cmd == "mcp") {
#ifdef MONTAGE_LIVE_BRIDGE
        // --live: the tools work on the project open in the running app (Tools > Agent Link), relayed to it.
        if (std::find(args.begin(), args.end(), "--live") != args.end()) return runLiveBridge(std::cin, std::cout);
#endif
        // A Model Context Protocol server on stdin/stdout: stdout carries only protocol messages.
        McpServer server;
        server.resumeStoredJobs();  // (background calls a crash or a restart cut short)
        return server.run(std::cin, std::cout);
    }
    if (cmd == "--version" || cmd == "version") {
        std::printf("Montage %s\n", MONTAGE_VERSION);
        return 0;
    }
    return usage();
}
