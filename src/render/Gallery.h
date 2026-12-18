// Montage — the colour gallery: stills of the Program monitor, each with the
// grade of the clip it shows, kept in albums. A still can be wiped against the picture (the Program monitor's compare
// divider) and its grade applied to other clips. Stills are files, beside the project in "Gallery/<project>/<album>":
// the picture as a PNG (as the viewer shows it, Rec.709) and the grade as JSON (its effects, where they sat among the
// clip's others, its node graph and the shared nodes the graph shows), so they outlive the project and can be copied.
#pragma once

#include <QImage>
#include <string>
#include <vector>

#include "core/EditOps.h"
#include "core/Model.h"
#include "media/Image.h"

namespace montage {

struct GalleryStill {
    std::string id;       // unique in its album
    std::string album;    // its folder's name
    std::string label;    // "1", "2"... unless renamed
    std::string picture;  // the PNG
    std::string clip, sequence, timecode;  // where it was grabbed
    std::string created;  // ISO date and time
    int width = 0, height = 0;
    // An HDR sequence's still also kept as it is, before the view's tone mapping: a half-float OpenEXR beside the PNG
    // (linear light in the sequence's primaries, 1.0 at SDR white, 203 nits) and the sequence's space ("rec2100pq",
    // "rec2100hlg"...). Empty for SDR stills and those grabbed by earlier versions.
    std::string hdrPicture, hdrSpace;
    // The grade.
    std::vector<Effect> effects;
    std::vector<int> anchors;
    GradeGraph graph;
    std::vector<SharedNode> sharedNodes;
    // The files of the bin items its matte nodes read, by the ids they had where it was grabbed (matteMediaFiles):
    // applied in another project, each matte reads that project's item with the file.
    std::map<Id, std::string> matteMedia;
};

// Shared albums: one folder of the user's ("Shared Albums" in their Montage folder), whose albums every project's
// Gallery lists beside its own. Tests may point it elsewhere ("" puts it back).
std::string sharedGalleryFolder();
void setSharedGalleryFolder(const std::string& folder);
// The albums that are there (none made for it, unlike a project's "Stills"), oldest first.
std::vector<std::string> sharedAlbums();

// The project's gallery folder (`projectPath` "" for a project not yet saved: the user's Montage folder).
std::string galleryFolder(const std::string& projectPath);
constexpr const char* kDefaultAlbum = "Stills";
// Its albums, oldest first ("Stills" always among them).
std::vector<std::string> galleryAlbums(const std::string& folder);
bool addAlbum(const std::string& folder, const std::string& name, std::string* error = nullptr);
// The stills of an album, oldest first.
std::vector<GalleryStill> galleryStills(const std::string& folder, const std::string& album);
// By its id, else its label (false when several have it).
bool findStill(const std::string& folder, const std::string& album, const std::string& idOrLabel, GalleryStill& out);

// Grabs the Program monitor's picture at `t` with the grade of the top clip there into `album` (made if need be);
// at most `maxWidth` pixels wide. False with `error` when no clip shows there.
bool grabStill(const Project& p, const Sequence& s, FrameTime t, const std::string& folder, const std::string& album,
               GalleryStill& out, std::string* error = nullptr, int maxWidth = 1920);
// The still's picture written out (PNG, JPEG, TIFF, or lossless JPEG XL, by extension), as Rec.709 as it is kept.
bool exportStillPicture(const GalleryStill& still, const std::string& path, std::string* error = nullptr);
// An HDR still as kept: code values in its space (`hdrSpace`), premultiplied RGBA as program frames are. False for a
// still with none or one that cannot be read.
bool readStillHdr(const GalleryStill& still, Image& out, std::string* error = nullptr);
bool removeStill(const std::string& folder, const GalleryStill& still);
// A copy of the still (its pictures and grade) in another album, of this gallery or another (a shared album): a new
// id there and the next label of that album.
bool copyStill(const std::string& fromFolder, const GalleryStill& still, const std::string& toFolder, const std::string& album,
               GalleryStill* copied = nullptr, std::string* error = nullptr);

// Split screen: several stills at once, each whole in a cell of a grid over the frame (two side by side, three or four
// in quarters, up to nine in thirds, up to sixteen in fourths), in the order given.
constexpr int kMaxSplitStills = 16;
struct SplitCell {
    int x = 0, y = 0, width = 0, height = 0;
};
std::vector<SplitCell> splitScreenCells(int count, int width, int height);
// The stills' pictures so laid out on black, `width` x `height`, each fitted to its cell keeping its shape (8-bit
// RGBA, Rec.709 as the pictures are kept); stills past kMaxSplitStills are left out, a missing picture leaves its cell
// black.
QImage splitScreenPicture(const std::vector<GalleryStill>& stills, int width, int height);
// False when another still of its album has the label.
bool renameStill(const std::string& folder, GalleryStill& still, const std::string& label, std::string* error = nullptr);
// The stills this run grabbed into the unsaved project's gallery (galleryFolder("")), moved to `folder` once the
// project has a file; how many.
int moveUntitledStills(const std::string& folder);
// (Another project took the unsaved one's place: its stills stay where they are.)
void forgetUntitledStills();

namespace edit {
// The still's grade in place of each clip's (their other effects and grade versions left alone).
Result applyStillGrade(Project& p, Sequence& s, const GalleryStill& still, const std::vector<Id>& clips);
}  // namespace edit

}  // namespace montage
