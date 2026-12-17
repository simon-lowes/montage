// Montage — tethered stills capture: a camera on USB taking stills straight into the project, through gphoto2 run as
// a separate program (GPL, on the LGPL libgphoto2; Montage links nothing of it and runs whichever gphoto2 is installed, or the program given).
// A session keeps the camera tethered (`gphoto2 --capture-tethered`): shots taken with the camera's own shutter button
// are saved to the session's folder as they are taken; a capture asked for here stops that a moment for
// `gphoto2 --capture-image-and-download`. With live view on, the camera's live picture is read
// (`gphoto2 --capture-movie --stdout`, a run of JPEGs) where the camera gives one, in place of the tethered wait. Each
// shot comes with what the file says of it (its Exif: camera, lens, ISO, shutter, aperture, focal length, when taken).
// A camera unplugged (or switched off) mid-session ends the session, with the reason: the shots saved so far stay.
#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <QImage>

class QTemporaryDir;

namespace montage {

struct TetherCamera {
    std::string model;  // "Canon EOS R5"
    std::string port;   // "usb:001,007"
};

// The cameras gphoto2 finds (`gphoto2 --auto-detect`); none, and why, when the program cannot be run.
std::vector<TetherCamera> detectTetherCameras(const std::string& program = "gphoto2", std::string* error = nullptr);

// What a still's Exif says of it (a JPEG's, or a TIFF-based raw file's: CR2, NEF, ARW, DNG...), as a media item's
// metadata: "camera", "lens", "iso", "shutter" ("1/125"), "aperture" ("f/5.6"), "focal_length" ("50 mm"); and when it
// was taken in `created` (ISO 8601, "" not known). Nothing for a file without Exif.
std::map<std::string, std::string> readStillMetadata(const std::string& path, std::string* created = nullptr);

struct TetherSettings {
    std::string program = "gphoto2";  // the gphoto2 to run
    std::string port;                 // the camera's port ("usb:001,007"); "" the first found
    std::string folder;               // where shots are saved (made if missing)
    std::string pattern = "%f.%C";    // their names, as gphoto2's --filename: %f the camera's name, %C its extension
    bool liveView = false;            // the camera's live picture read from the start
};

struct TetherShot {
    int number = 0;       // in the session, from 1, in the order saved
    std::string path;     // the file saved
    std::string created;  // when taken (Exif), "" not known
    std::map<std::string, std::string> metadata;
    bool asked = false;   // a capture asked for (else the camera's own button)
};

class TetherSession {
public:
    TetherSession();
    ~TetherSession();  // stops it
    TetherSession(const TetherSession&) = delete;
    TetherSession& operator=(const TetherSession&) = delete;

    // Called on the session's own thread (keep them brief): each shot saved, in order; the live picture renewed; the
    // session over ("" stopped here, else why: the camera unplugged, or gphoto2 failing).
    std::function<void(const TetherShot&)> onShot;
    std::function<void()> onLiveFrame;
    std::function<void(const std::string& error)> onEnded;

    // Starts it: false, and why, when it is running or the folder cannot be made. (A camera missing is found when
    // gphoto2 runs, and ends the session through onEnded.)
    bool start(const TetherSettings& settings, std::string* error = nullptr);
    void capture();                 // a shot, as soon as the camera is free (asked again while one runs: another)
    void setLiveView(bool on);
    void stop();                    // waits for gphoto2 to finish
    bool running() const { return running_; }
    bool liveView() const { return liveView_; }
    int shots() const { return shots_; }
    QImage liveFrame() const;       // the latest live picture (null without live view)
    std::string lastError() const;  // a capture that failed, or why the session ended
    std::vector<std::string> log() const;  // what gphoto2 said, the last 200 lines

private:
    void run();
    bool runCapture();
    std::string runWatch(bool live);
    void addLine(const std::string& line);
    void shotSaved(const std::string& path, QTemporaryDir& staging, bool asked);

    TetherSettings settings_;
    std::thread thread_;
    std::atomic<bool> running_{false}, stop_{false}, liveView_{false};
    std::atomic<int> pending_{0}, shots_{0};
    mutable std::mutex mutex_;
    QImage live_;
    std::string error_;
    std::vector<std::string> log_;
};

}  // namespace montage
