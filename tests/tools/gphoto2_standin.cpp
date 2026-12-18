// A stand-in for gphoto2, for the tests of media/Tether.h: it answers the commands Montage gives gphoto2 as gphoto2
// does, for a pretend camera whose shots are files waiting in a folder. A test program built with the tests, never
// with Montage; Montage runs gphoto2 as a separate program and links nothing of it, and this lets Montage's side be
// checked without a camera.
//
// MONTAGE_TEST_GPHOTO2_CARD: the folder of the shots the camera takes, one a press, in name order.
// MONTAGE_TEST_GPHOTO2_STATE: a file holding how many shots have been taken (kept across runs).
// MONTAGE_TEST_GPHOTO2_PRESSES: the camera's own shutter button is pressed (by the photographer) while it is tethered,
// a fifth of a second apart, until this many shots have been taken in all; 0 when not set.
// MONTAGE_TEST_GPHOTO2_UNPLUG: the camera is unplugged after this many shots: the next command, or a tethered wait,
// fails as gphoto2 does when the camera has gone. Not set: never.
// MONTAGE_TEST_GPHOTO2_PREVIEW: a JPEG sent over and over as the live view (--capture-movie --stdout).
// MONTAGE_TEST_GPHOTO2_LOG: each run's arguments are added to this file as a line.
// MONTAGE_TEST_GPHOTO2_RAM: the camera captures to its own memory, as many do when tethered: it names each shot
// "capt0000" with its extension, counting from 0 again in each run of gphoto2.
// MONTAGE_TEST_GPHOTO2_DETECT_DELAY: looking for cameras (--auto-detect) takes this many milliseconds, as it can on a
// busy USB bus.
// MONTAGE_TEST_GPHOTO2_LATE_RENAME: each shot is written under a name of the stand-in's own, "Saving file as" said,
// and the shot renamed to that name only this many milliseconds after (as gphoto2 itself saves a file: it says the
// name, then renames the file it wrote to it).
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

namespace fs = std::filesystem;

volatile std::sig_atomic_t interrupted = 0;
void onSignal(int) { interrupted = 1; }

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

int taken() {
    std::ifstream in(env("MONTAGE_TEST_GPHOTO2_STATE"));
    int n = 0;
    in >> n;
    return n;
}

void setTaken(int n) { std::ofstream(env("MONTAGE_TEST_GPHOTO2_STATE"), std::ios::trunc) << n << '\n'; }

bool unplugged() {
    const std::string u = env("MONTAGE_TEST_GPHOTO2_UNPLUG");
    return !u.empty() && taken() >= std::atoi(u.c_str());
}

int gone() {
    std::fprintf(stderr, "\n*** Error (-52: 'Could not find the requested device on the USB port') ***\n\n");
    std::fflush(stderr);
    return 1;
}

std::vector<fs::path> card() {
    std::vector<fs::path> shots;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(env("MONTAGE_TEST_GPHOTO2_CARD"), ec))
        if (e.is_regular_file()) shots.push_back(e.path());
    std::sort(shots.begin(), shots.end());
    return shots;
}

// The camera takes its next shot and it is saved as `pattern` says (%f the camera's name for it without its
// extension, %C its extension, %n its number from 0, %% a percent sign), as gphoto2 reports it.
bool shoot(const std::string& pattern, bool keep) {
    static int ramCount = 0;  // (a camera capturing to its memory counts its shots afresh in each run)
    const std::vector<fs::path> shots = card();
    const int n = taken();
    if (n >= int(shots.size())) {
        std::fprintf(stderr, "\n*** Error (-110: 'I/O in progress') ***\n\n");
        return false;
    }
    const fs::path& shot = shots[size_t(n)];
    std::string name = shot.stem().string();
    const std::string ext = shot.extension().string().substr(shot.extension().empty() ? 0 : 1);
    if (!env("MONTAGE_TEST_GPHOTO2_RAM").empty()) {
        char capt[32];
        std::snprintf(capt, sizeof capt, "capt%04d", ramCount++);
        name = capt;
    }
    std::string out;
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] != '%' || i + 1 == pattern.size()) {
            out += pattern[i];
            continue;
        }
        const char c = pattern[++i];
        if (c == 'f') out += name;
        else if (c == 'C') out += ext;
        else if (c == 'n') out += std::to_string(n);
        else out += c;
    }
    std::printf("New file is in location /store_00020001/DCIM/100TEST/%s on the camera\n", shot.filename().string().c_str());
    const int late = std::atoi(env("MONTAGE_TEST_GPHOTO2_LATE_RENAME").c_str());
    const std::string written = late > 0 ? "tmpfile" + std::to_string(n) : out;
    std::error_code ec;
    fs::copy_file(shot, written, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        std::fprintf(stderr, "\n*** Error (-1: 'Unspecified error') ***\n\n");
        return false;
    }
    std::printf("Saving file as %s\n", out.c_str());
    if (late > 0) {
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::milliseconds(late));
        fs::rename(written, out, ec);
    }
    // (without --keep, gphoto2 deletes the camera's copy once it is saved)
    std::printf("%s file /store_00020001/DCIM/100TEST/%s on the camera\n", keep ? "Keeping" : "Deleting", shot.filename().string().c_str());
    std::fflush(stdout);
    setTaken(n + 1);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::vector<std::string> args(argv + 1, argv + argc);
    if (const std::string log = env("MONTAGE_TEST_GPHOTO2_LOG"); !log.empty()) {
        std::ofstream l(log, std::ios::app);
        for (const std::string& a : args) l << a << ' ';
        l << '\n';
    }
    auto has = [&](const char* a) { return std::find(args.begin(), args.end(), a) != args.end(); };
    std::string pattern = "%f.%C";
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == "--filename") pattern = args[i + 1];

    if (has("--version")) {
        std::printf("gphoto2 2.5.28 (stand-in)\n");
        return 0;
    }
    if (has("--auto-detect")) {
        if (const int delay = std::atoi(env("MONTAGE_TEST_GPHOTO2_DETECT_DELAY").c_str()); delay > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        std::printf("Model                          Port\n----------------------------------------------------------\n");
        if (!unplugged()) std::printf("Test Camera Mark II            usb:001,007\n");
        return 0;
    }
    if (unplugged()) return gone();
    const bool keep = has("--keep");
    if (has("--capture-image-and-download")) return shoot(pattern, keep) ? 0 : 1;
    if (has("--capture-tethered")) {
        std::printf("Waiting for events from camera. Press Ctrl-C to abort.\n");
        std::fflush(stdout);
        const int presses = std::atoi(env("MONTAGE_TEST_GPHOTO2_PRESSES").c_str());
        while (!interrupted) {
            for (int i = 0; i < 20 && !interrupted; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (interrupted) break;
            if (unplugged()) return gone();
            if (taken() < presses && !shoot(pattern, keep)) return 1;
        }
        std::printf("Cancelling...\n");
        return 0;
    }
    if (has("--capture-movie") && has("--stdout")) {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        std::ifstream in(env("MONTAGE_TEST_GPHOTO2_PREVIEW"), std::ios::binary);
        const std::string jpeg((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (jpeg.empty()) {
            std::fprintf(stderr, "\n*** Error (-6: 'Unsupported operation') ***\n\n");
            return 1;
        }
        while (!interrupted) {
            if (unplugged()) return gone();
            std::fwrite(jpeg.data(), 1, jpeg.size(), stdout);
            std::fflush(stdout);
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
        return 0;
    }
    std::fprintf(stderr, "*** Error: No camera found. ***\n");
    return 1;
}
