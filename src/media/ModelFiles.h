// Montage — machine-learning models that are downloaded on first use: where
// each pack lives, which files it needs, and how to check them.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace montage {

struct ModelFile {
    std::string name;    // file name in the pack's folder
    std::string url;     // where it is downloaded from (a pinned revision)
    std::string sha256;  // checked after downloading
    int64_t bytes = 0;
};

struct ModelPack {
    std::string id;           // folder name under the models folder, e.g. "edgetam-video"
    std::string title;        // for people, e.g. "object model"
    std::string directoryEnv; // environment variable naming the folder instead
    std::string parentEnv;    // or naming a folder holding it (as <folder>/<id>), for families of packs
    std::string urlEnv;       // environment variable replacing every file's folder URL (a mirror, or file:// in tests)
    std::vector<ModelFile> files;
    // The licence its weights are published under (an SPDX identifier, e.g. "MIT"); "" = not stated here. The models
    // Simple mode offers in its one download prompt state theirs, and only licences Montage accepts are offered.
    std::string licence;
    // For a model kept among others in one folder (the transcription models): that folder, in place of one named after
    // `id`; and the folder address its files are fetched from in place of their own ("" = their own), after urlEnv.
    std::string (*sharedFolder)() = nullptr;
    std::string (*mirror)() = nullptr;

    std::string directory() const;
    std::string path(const ModelFile& f) const;
    std::string url(const ModelFile& f) const;
    int64_t bytes() const;
    // Every file is present with its expected size.
    bool installed() const;
};

// The folder downloaded models go in (app data location).
std::string modelsDirectory();
// SHA-256 of the file matches (and its size). It reads the whole file, some seconds for a large one: not for the window's
// thread. Setting `cancel` ends it early, with false.
bool modelFileVerified(const std::string& path, const ModelFile& f, const std::atomic<bool>* cancel = nullptr);
// Whether a model's weights may be downloaded for Montage under this licence (SPDX): permissive licences that put no
// limit on use (MIT, Apache-2.0, BSD-2-Clause, BSD-3-Clause, CC0-1.0, CC-BY-4.0). Not stated, or any other: false.
bool modelLicenceAccepted(const std::string& spdx);
// Its readable name ("Apache License 2.0"), or the identifier itself.
std::string modelLicenceName(const std::string& spdx);
// Whether a model's weights may be used in Montage under this licence (SPDX): one that lets anyone use and pass on
// the weights, commercially too, on terms a GPL-3.0 program can meet. Those modelLicenceAccepted takes, and
// CC-BY-SA-4.0 (Creative Commons lists GPL-3.0 as compatible with it). Not stated, or any other: false.
bool modelLicenceUsable(const std::string& spdx);
// Before a pack's weights are used: its licence is one modelLicenceUsable takes and each file matches its SHA-256
// (a file is hashed again only when its size or time changes). False with the reason otherwise.
bool modelPackChecked(const ModelPack& pack, std::string* error = nullptr);
// Whether a single relative weight name unpacked from a model archive (after "/data/") is a safe flat filename:
// non-empty, no path separators, drive specifiers, NUL/control bytes, or ".." traversal components.
bool isSafeModelEntryName(const std::string& name);
// Validates `relativeName` and resolves its canonical destination strictly inside `dataDir` (rejecting symlinks
// and any path escaping `dataDir`).
bool resolveModelUnpackPath(const std::string& dataDir, const std::string& relativeName, std::string& outPath,
                            std::string* error = nullptr);

}  // namespace montage
