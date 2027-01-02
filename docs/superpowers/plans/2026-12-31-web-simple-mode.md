# Simple Mode in the Browser Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or
> superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A web page where a beta tester adds their own clips, gets Montage's real Ideas, edits the story row and
exports a video, with nothing leaving their computer.

**Architecture:** Part of Montage's engine (ideas, recipes, edit operations, the analysis maths) is compiled to
WebAssembly with Qt 6.8 for WebAssembly and runs in a Web Worker. The page decodes media (WebCodecs) and hands frames
and samples to the engine through a new media-reading seam, whose native side is today's FFmpeg code. A plain
HTML/JS page draws Simple mode, plays the cut and exports with WebCodecs. It is served by nginx on Dokploy.

**Tech Stack:** C++20, Qt 6.8.3 (wasm_singlethread) + Emscripten 3.1.56 (the version Qt 6.8 names), embind, plain
ES modules, Mediabunny (vendored, MPL-2.0) for demuxing and muxing, Node 22 (`node --test`), Puppeteer, nginx,
Dokploy.

**Spec:** `docs/superpowers/specs/2026-12-31-web-simple-mode-design.md` (read it with this plan).

## Global Constraints

- The desktop app's behaviour, look and project files do not change. Every engine change keeps the native results
  byte-for-byte the same; the full native suite (`ctest` in `build/`) passes unchanged after each native task.
- The idea, recipe and story-row logic exists once, in C++. JavaScript only calls the engine and draws.
- Nothing leaves the tester's computer: no uploads, no analytics, no cookies, no third-party requests. The only
  network call the page makes after loading is the feedback form's POST, when the tester presses Send.
- The web engine links Qt Core and Qt Gui only and links with `-sERROR_ON_UNDEFINED_SYMBOLS=1`.
- Qt 6.8 LTS for WebAssembly, single-threaded; the native build stays on its current Qt. Code compiled for the web
  must build with both.
- A recipe that cannot run in the browser is left out of the generator's list, never shown and then failed.
- Vendored JS libraries: GPL-3.0-compatible licences only, each listed in `web/vendor/LICENSES.md`.
- Export: Phone 1080 x 1920, Widescreen 1920 x 1080, Square 1080 x 1080; MP4 (H.264 + AAC), else WebM (VP9 +
  Opus); loudness -14 LUFS.
- Browsers: current desktop Chrome, Edge, Firefox, Safari. Without WebCodecs, or under 900 px wide, the page says so
  and links to the downloads.
- Repository rules: `git commit -s`; no competing editors' product names in commits or docs; no new `tr(...)` strings
  in `src/app/`; never edit `Not done:` lines in `PROGRESS.md`.
- Never `cd` in scripts run by agents; pass working directories instead.

## Decisions this plan makes (the spec left them to the builder)

- `montage_web` is a **separate small CMake project** in `web/engine/`, which lists the engine files it takes in
  `web/engine/engine-sources.cmake`. The main `CMakeLists.txt` is not touched by the web build.
- The JavaScript binding is **embind**, with JSON strings and typed arrays crossing it.
- Frames and sound are decoded with **Mediabunny** (demux + WebCodecs decode) in the page, and muxed with it on export.
- The reports go to **a Montage copy of the Toys relay** (`server/reports/`). The Toys relay allows a single origin
  and insists on `TOYS ` setup lines, so it is copied and adapted rather than widened. Same Resend settings.
- The size budget is set from the first optimised build (Task 13): measured gzip size + 15 %, rounded up to 0.5 MB.

## Owner's rulings after the plan (31 Dec 2026)

- **Steady shaky shots is left out of the first version (confirmed).** The page must make clear it is a rudimentary
  version (Task 8's banner and "What's missing" list).
- **Steady shaky shots, the reason:** Its stabiliser (`analyzeClipStabilization` →
  `media/Tracking` → `analyzeCameraMotion`) reads every frame at tracking size. Serving that from the browser means
  holding hundreds of MB of frames or pausing WebAssembly for async decoding, so it is removed from the web
  generator's recipe list (the anti-goal rule). The other three footage-reading polish recipes run.

## Review Focus

- **A file the browser cannot decode** (HEVC on Firefox, a ProRes MOV, a corrupt file): its tile shows the plain
  reason, no ideas use it, and the rest of the session is unaffected. Test in Task 9.
- **A long file** (a 20-minute 4K phone video): analysis memory stays bounded (frames kept at 64 x 36, dropped to 4 a
  second once the analyses finish) and the page stays responsive. Test in Task 6 (store) and Task 9 (timing).
- **Closing or reloading the tab mid-work**: the browser's leave warning shows whenever the story row has clips. Test
  in Task 10.
- **Export cancelled, or the tab hidden mid-export**: Cancel stops encoding, frees the encoders and leaves no partial
  download; a hidden tab keeps exporting. Test in Task 12.
- **Fresh profile, storage blocked** (private window, storage denied): the page works and preferences just do not
  persist; no exception reaches the console. Test in Task 8.

---

## File Structure

Native engine (changed for the seam and the splits; each compiled in both builds):

- `src/media/MediaReader.h` / `.cpp` — **new**. The seam: `montage::reading::openPictures`, `sound`,
  `soundStereoBlocks`. Native `.cpp` wraps `VideoDecoder`, `decodeAudio`, `decodeAudioStereoBlocks`.
- `src/media/LoudnessMeter.cpp` — **new**. `LoudnessMeter` and both `measureLoudness` overloads, moved out of
  `Loudness.cpp` unchanged. `Loudness.h` is not changed.
- `src/media/SceneCuts.h` / `.cpp` — **new**. `detectSceneCuts` moved out of `media/Analysis.cpp`, reading through the
  seam. `Analysis.h` includes `SceneCuts.h` so callers are unchanged.
- `src/render/Liveliness.h` / `.cpp` — **new**. The Simple-mode analyses (`analyseLiveliness`, `analyseSceneCuts`),
  moved out of `app/SimpleAnalysis.cpp`'s lambdas so both builds run the same code.
- Modified to read through the seam: `render/Highlights.cpp`, `render/PolishRecipes.cpp` (`brightnessOf`),
  `render/AutoMix.cpp`, `media/AutoDuck.cpp`, `media/Beats.cpp` (`decodeMono`), `media/Reframe.cpp`.
- `src/CMakeLists.txt` — adds the new `.cpp` files to `montage_engine`.

Web engine (`web/engine/`, built only for the web):

- `CMakeLists.txt`, `engine-sources.cmake` — the module build.
- `WebMedia.h` / `.cpp` — the in-memory store of frames and sound the page hands in.
- `WebMediaReader.cpp` — the seam's web side, over `WebMedia`.
- `Resample.h` / `.cpp` — float resampling for the seam's sound at rates other than 48 kHz.
- `Unavailable.cpp` — "not available in the web preview" definitions for `VideoDecoder`, `decodeAudio*`,
  `MotionData`, `VisualSearch`, `Ofx`, and the `Loudness.cpp` parts the web does not build.
- `Session.h` / `.cpp` — one tester's session: project, history, generator, analysis results.
- `Bindings.cpp` — embind exports of `Session`.
- `tests/engine_tests.cpp` — C++ tests of the web-only files, run under Node.
- `parity/ideas_dump.cpp` — prints the idea fixtures' ideas as JSON; built natively and for the web.

Page (`web/`): `index.html`, `beta/index.html`, `style.css`, `app.js`, `worker.js`, `engine-client.js`,
`media/decode.js`, `media/analyse.js`, `ui/tiles.js`, `ui/ideas.js`, `ui/story.js`, `ui/player.js`, `ui/report.js`,
`export/export.js`, `export/mix.js`, `vendor/mediabunny.mjs`, `vendor/LICENSES.md`, `starter/` (copied at build).

Tooling: `scripts/build-web.sh`, `scripts/verify-web.mjs`, `Dockerfile.web`, `deploy/nginx-web.conf`,
`.github/workflows/web.yml`, `server/reports/` (relay), `scripts/deploy-report-relay.py`, `scripts/deploy-web.py`.

---

### Task 1: Loudness meter in a file of its own

**Files:**
- Create: `src/media/LoudnessMeter.cpp`
- Modify: `src/media/Loudness.cpp` (remove what moved), `src/CMakeLists.txt` (add the file to `montage_engine`)
- Test: `tests/test_media.cpp`

**Interfaces:**
- Produces: `LoudnessMeter`, `measureLoudness(const AudioBuffer&, int64_t, int64_t)`,
  `measureLoudness(const float*, int64_t, int, const double*, int)` defined in `LoudnessMeter.cpp`, which includes no
  FFmpeg header. Declarations stay in `media/Loudness.h`.

- [ ] **Step 1: Write the failing test** `loudnessMeterNeedsNoFfmpeg` in `tests/test_media.cpp`: reads
  `MONTAGE_SOURCE_DIR "/src/media/LoudnessMeter.cpp"` and `QVERIFY(!text.contains("libav"))`; and measures a
  1 kHz sine of peak 0.1 (-20 dBFS) in both channels, 48 kHz, 5 s, with `measureLoudness`:
  `QVERIFY(r.valid && qAbs(r.integrated - (-20.0)) < 0.1)` (a full-scale 1 kHz sine in one channel reads -3.01 LUFS).
  Add `MONTAGE_SOURCE_DIR` as a compile definition of `test_media` if it is not there.
- [ ] **Step 2: Run** `ctest --test-dir build -R test_media -V` with `-function loudnessMeterNeedsNoFfmpeg`. Expected:
  FAIL, the file does not exist.
- [ ] **Step 3: Move** the `LoudnessMeter` implementation (its `Impl`, the true-peak filter, `gated`, `toLufs`,
  `rangeOf` and whatever else only it uses) and both `measureLoudness` overloads into `LoudnessMeter.cpp` without
  changing a line of their bodies. Whatever both files need goes into an unnamed namespace in each or, if larger
  than a few lines, a `media/LoudnessDetail.h`.
- [ ] **Step 4: Run** the new test and the whole native suite (`ctest --test-dir build`). Expected: all PASS.
- [ ] **Step 5: Commit** `git commit -s -m "media: loudness meter in a file of its own"`.

### Task 2: The media-reading seam (native side)

**Files:**
- Create: `src/media/MediaReader.h`, `src/media/MediaReader.cpp`, `src/media/SceneCuts.h`, `src/media/SceneCuts.cpp`
- Modify: `src/media/Analysis.h` / `.cpp` (move `detectSceneCuts` out; `Analysis.h` includes `SceneCuts.h`),
  `render/Highlights.cpp`, `render/PolishRecipes.cpp`, `render/AutoMix.cpp`, `media/AutoDuck.cpp`,
  `media/Beats.cpp`, `media/Reframe.cpp`, `src/CMakeLists.txt`
- Test: `tests/test_footage.cpp` (has `footage::make`), `tests/test_media.cpp` (has `writeWav`)

**Interfaces:**
- Produces, in `media/MediaReader.h`:

```cpp
namespace montage::reading {
// A file's pictures, for the analyses and recipes that look at footage themselves. Not thread safe.
class Pictures {
public:
    virtual ~Pictures() = default;
    virtual double duration() const = 0;  // seconds
    virtual double fps() const = 0;       // as VideoDecoder::fps()
    virtual bool still() const = 0;
    virtual Frame16Ptr frameAt(double t, int width, int height) = 0;  // null: none there
};
std::unique_ptr<Pictures> openPictures(const std::string& path, std::string* error = nullptr);
AudioBufferPtr sound(const std::string& path, int sampleRate, std::string* error = nullptr,
                     const std::atomic<bool>* cancel = nullptr, const std::vector<int>& channels = {});
bool soundStereoBlocks(const std::string& path, int sampleRate, size_t block,
                       const std::function<bool(const std::vector<float>& stereo)>& sink,
                       std::string* error = nullptr, const std::atomic<bool>* cancel = nullptr);
}
```

  Native `MediaReader.cpp`: `Pictures` over a `VideoDecoder` (frameAt passes `highQuality=false, planes=false`, as
  every caller does today); `sound` and `soundStereoBlocks` forward to `decodeAudio` / `decodeAudioStereoBlocks` with
  today's defaults.

- [ ] **Step 1: Write the failing tests.**
  - `test_footage`: `readerPicturesMatchDecoder`: make a 2 s 25 fps clip with `footage::make`, read frames at
    t = 0.02, 0.5, 1.98 at 64 x 36 from `openPictures` and from a `VideoDecoder`; `QCOMPARE` the `px` vectors,
    `duration()`, `fps()`, `still()`.
  - `test_media`: `readerSoundMatchesDecoder`: `writeWav(path, 48000, 1.0, 0.5f, -0.25f)`; compare
    `reading::sound(path, 16000)` with `decodeAudio(path, 16000)` sample for sample, and the blocks of
    `soundStereoBlocks(path, 16000, 16000, …)` with `decodeAudioStereoBlocks`'s.
- [ ] **Step 2: Run** both. Expected: FAIL to compile (`reading` undeclared).
- [ ] **Step 3: Implement** `MediaReader.cpp`.
- [ ] **Step 4: Run** both tests. Expected: PASS.
- [ ] **Step 5: Move callers onto the seam,** one `VideoDecoder`/`decodeAudio*` use at a time, each a mechanical swap
  with no change of times, sizes or rates: `Highlights.cpp` (`highlightSoundScores` → `soundStereoBlocks`,
  `highlightMotionScores` → `openPictures`), `PolishRecipes.cpp` `brightnessOf`, `AutoMix.cpp:246`,
  `AutoDuck.cpp:129`, `Beats.cpp` `decodeMono`, `Reframe.cpp:193`, and `detectSceneCuts` (moved to `SceneCuts.cpp`).
  Leave `Tracking`, `ClipAnalysis`, `MediaPool` and everything else on `VideoDecoder`.
- [ ] **Step 6: Run** the whole native suite. Expected: all PASS, with no test changed.
- [ ] **Step 7: Commit** `git commit -s -m "media: a seam for the analyses and recipes that read footage"`.

### Task 3: Simple mode's analyses shared by both builds

**Files:**
- Create: `src/render/Liveliness.h`, `src/render/Liveliness.cpp`
- Modify: `src/app/SimpleAnalysis.cpp` (the `SceneCuts` and `Liveliness` cases call the new functions),
  `src/CMakeLists.txt`
- Test: `tests/test_render.cpp`

**Interfaces:**
- Produces, in `render/Liveliness.h`:

```cpp
namespace montage {
struct LivelinessResult {
    std::vector<double> loudness, movement;  // each kHighlightStep, 0..1
    double lufs = 0;                         // 0: not measured or silent
};
// What Simple mode's background analysis works out for a video: the lambda bodies of app/SimpleAnalysis.cpp, moved.
bool analyseLiveliness(const MediaItem& m, LivelinessResult& out, const std::function<void(double)>& progress,
                       const std::atomic<bool>* cancel, std::string* error);
bool analyseSceneCuts(const MediaItem& m, std::vector<double>& cuts, const std::function<void(double)>& progress,
                      const std::atomic<bool>* cancel, std::string* error);
}
```

  Both read only through `reading::` (the "could not be read" check in the scene-cut case uses `openPictures`
  instead of a `VideoDecoder`). Error strings stay exactly as today ("The video has no length", "Its pictures could
  not be read", "Its sound could not be read").

- [ ] **Step 1: Write the failing test** `livelinessSharedMatchesSimpleAnalysis`: on a `footage::make` clip with sound,
  `analyseLiveliness` gives `loudness.size() == ceil(duration / kHighlightStep)`, `movement.size()` the same, and
  `lufs < 0`; on a missing file it returns false with `error == "Its pictures could not be read"` or the sound one,
  as the current code does for that case. Record today's values first by running the existing
  `SimpleAnalysis` path on the same clip and assert equality with them.
- [ ] **Step 2: Run.** Expected: FAIL to compile.
- [ ] **Step 3: Move** the bodies; `SimpleAnalysis.cpp` keeps `analyseShared`, the JSON and progress wiring.
- [ ] **Step 4: Run** the test and the whole native suite. Expected: all PASS.
- [ ] **Step 5: Commit** `git commit -s -m "render: Simple mode's analyses in the engine, for every build"`.

### Task 4: The web engine builds, with no undefined symbol

**Files:**
- Create: `web/engine/CMakeLists.txt`, `web/engine/engine-sources.cmake`, `web/engine/Unavailable.cpp`,
  `web/engine/tests/engine_tests.cpp`, `scripts/build-web.sh`
- Test: `web/engine/tests/engine_tests.cpp` (a `main` with a small `CHECK` macro; exits non-zero on failure)

**Interfaces:**
- Produces: CMake targets `montage_web_core` (static library of the engine files + web files), `montage_web`
  (the module: `MODULARIZE=1`, `EXPORT_NAME=MontageEngine`, `ENVIRONMENT=web,worker,node`, `-Oz`, embind),
  `engine_tests` (Node executable). `scripts/build-web.sh [--debug] [--out DIR]` builds all three with
  `~/Qt/6.8.3/wasm_singlethread/bin/qt-cmake -G Ninja -DQT_HOST_PATH=…/gcc_64` (paths from `QT_WASM` / `QT_HOST`
  environment variables, defaulting to those) and copies `montage_web.{js,wasm}` to `web/engine-build/` (gitignored).
- `engine-sources.cmake` starts from the spike's file set (the 36 files in the spike's `sources.txt`, in the
  conversation's scratch `wasm-spike/`; the spec names the main ones) plus `media/LoudnessMeter.cpp`,
  `media/SceneCuts.cpp`, `render/Liveliness.cpp`, `core/SimpleStory.cpp`, `core/History.cpp`,
  `core/ProjectState.cpp`, `core/StarterPack.cpp`, and whatever else the link asks for. `media/MediaReader.cpp` is
  never in it (Task 5's `WebMediaReader.cpp` is the web side).

- [ ] **Step 1: Write the failing test**: `engine_tests.cpp` with `builtinRecipesLink` —
  `CHECK(!montage::ideas::builtinRecipes().empty())` — and `visualSearchSaysNo` —
  `CHECK(!montage::visualSearchAvailable())`; `picturesNotOpenedWithoutTheStore` is added in Task 5.
- [ ] **Step 2: Run** `scripts/build-web.sh`. Expected: FAIL (no CMake project).
- [ ] **Step 3: Write** the CMake project and `Unavailable.cpp`. Every definition there sets the error to
  "<what> is not available in the web preview" and returns the failing value. `VideoDecoder`'s constructor and
  destructor are defined normally in `Unavailable.cpp`, including the headers of its members' types; any of those
  types' destructors the link then asks for get definitions there too. No mangled-name definitions. Link with
  `-sERROR_ON_UNDEFINED_SYMBOLS=1`.
- [ ] **Step 4: Run** `scripts/build-web.sh && node web/engine-build/engine_tests.js`. Expected: builds; prints
  `2 passed`, exits 0.
- [ ] **Step 5: Run** the native suite once more (nothing native changed). Expected: PASS.
- [ ] **Step 6: Commit** `git commit -s -m "web: the engine builds for WebAssembly"`; add `web/engine-build/` to
  `.gitignore`.

### Task 5: The store the page fills, and the seam's web side

**Files:**
- Create: `web/engine/WebMedia.h` / `.cpp`, `web/engine/WebMediaReader.cpp`, `web/engine/Resample.h` / `.cpp`
- Modify: `web/engine/engine-sources.cmake`, `web/engine/tests/engine_tests.cpp`

**Interfaces:**
- Produces, in `WebMedia.h`:

```cpp
namespace montage::web {
constexpr int kFrameW = 64, kFrameH = 36;  // = media/Analysis.cpp kW, kH
constexpr int kSoundRate = 48000;          // stereo, interleaved float
// Frames arrive in time order, RGBA8, kFrameW x kFrameH each.
void addFrames(const std::string& path, const std::vector<double>& times, const uint8_t* rgba, size_t count);
void setPictureFacts(const std::string& path, double duration, double fps, bool still);
void setSound(const std::string& path, std::vector<float> stereo48k);
void keepFramesEvery(const std::string& path, double seconds);  // after analysis: drop to one per `seconds`
void forget(const std::string& path);
size_t bytesHeld();
}
```

  `WebMediaReader.cpp` defines `reading::openPictures` (null + "Its pictures are not ready" when no facts were set),
  `frameAt` (the stored frame nearest `t`, scaled to the asked size with `Image` scaling already in the engine,
  converted to `Frame16`), `reading::sound` / `soundStereoBlocks` (resampled from 48 kHz with `web::resample`;
  mono when `channels` asks one channel: the two averaged).
- `Resample.h`: `std::vector<float> resample(const std::vector<float>& interleaved, int channels, int from, int to);`
  windowed-sinc (Kaiser, 32 taps a side) or equivalent.

- [ ] **Step 1: Write the failing tests** in `engine_tests.cpp`:
  - `picturesNotOpenedWithoutTheStore`: `openPictures("x")` is null with that error.
  - `nearestFrameServed`: add frames at 0, 0.25, 0.5 with fills 10, 20, 30; `frameAt(0.3, 64, 36)` has red
    `== 20 * 257`; `frameAt(0.4, 32, 18)` is 32 x 18 with red `30 * 257`.
  - `keepFramesEveryDrops`: 100 frames at 25 fps, `keepFramesEvery(path, 0.25)` leaves 16, `bytesHeld()` falls to
    `16 * 64 * 36 * 4`.
  - `resampledSineKeepsLevel`: 1 kHz sine, amplitude 0.5, 48 kHz → 16 kHz: RMS within 1 % of `0.5 / sqrt(2)`,
    length `16000 ± 1` per second.
  - `soundBlocksCoverAll`: 2.5 s of sound in 1 s blocks at 16 kHz gives blocks of 32000, 32000, 16000 floats.
- [ ] **Step 2: Run** `scripts/build-web.sh && node web/engine-build/engine_tests.js`. Expected: FAIL to link.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run.** Expected: all pass.
- [ ] **Step 5: Commit** `git commit -s -m "web: frames and sound from the page, through the seam"`.

### Task 6: The session and its JavaScript binding

**Files:**
- Create: `web/engine/Session.h` / `.cpp`, `web/engine/Bindings.cpp`, `web/tests/engine.test.mjs`
- Modify: `web/engine/engine-sources.cmake`

**Interfaces:**
- Produces `class montage::web::Session` and the embind class `Session` with these methods (JSON in and out as
  strings; `{"ok":false,"error":"…"}` on failure, never an exception across the binding):

| Method | In | Out |
|---|---|---|
| `addMedia(json)` | `{path, name, kind:"video"\|"still"\|"audio", duration, width, height, fps, hasAudio}` | `{id}` |
| `addFrames(path, timesF64, rgbaU8)`, `setSound(path, f32)` | typed arrays | — (forwards to `web::`) |
| `analyse(id)` | | runs `analyseSceneCuts` + `analyseLiveliness` (videos) or `detectBeatsInFile` (audio ≥ `kMinMusicSeconds`) and `lufs`, fills a `StoredAnalysis` (`markDone` / `markFailed` as the desktop does), sets `MediaItem::analysis`, then `keepFramesEvery(path, 0.25)`. `{done:[…], failed:{…}}` |
| `ideas(count)` / `nextIdea(onScreenJson)` | | `[{key, recipe, title, why, seconds, shape}]` via `IdeaGenerator::first` / `next` on `materialOf(project)` |
| `previewIdea(key)` | | the idea's cut as the `sequence()` JSON (via `proposal::preview`), the project untouched |
| `useIdea(key)` | | `proposal::apply` + `generator.used`; one history step "Use idea"; the new `sequence()` |
| `dismissIdea(key, reasons)` | `reasons`: `ideas::Reason*` bit mask | `generator.dismiss` + `proposal::dismiss(fingerprint, title)` |
| `adjustIdea(key, settingsJson)` | `{seconds, shape, pace, order, music}` | the adjusted idea via `IdeaGenerator::adjusted` |
| `edit(actionJson)` | `{op, …}`; `op` one of `add, addMusic, addVoice, addTitle, move, trim, split, remove, moveOnRow, swapOnRow, setVolume, setSpeed, setFill, setText, setFade, setDissolveAfter`; arguments as `core/SimpleStory.h` names them | calls the `simple::` function; on success one `History` step labelled by `op`; the new `sequence()` |
| `undo()` / `redo()` | | `History::undo/redo`; `sequence()` |
| `sequence()` | | `{fps, width, height, frames, rows:{story,titles,music,voice:[{id, mediaId, path, start, frames, in, speed, volumeDb, fill, fadeIn, fadeOut, dissolveAfter, text}]}}` from `simple::storyOf` |
| `titleImage(clipId, w, h)` | | RGBA8 `Uint8Array` of the title drawn by the engine's title renderer (Task 11 may replace) |
| `measureLoudness(f32Stereo48k)` | | `{integrated, truePeakDb, valid}` |
| `preferences()` / `setPreferences(json)` | | `{prefs: IdeaPreferences::toJson(), dismissed:[{fingerprint,title}]}`; the generator gets them with `persist=false` |
| `forgetPreferences()` | | clears both |
| `reframe(clipId, shape)` | | added in Task 12 |

  The generator's recipe list is `builtinRecipes()` minus recipes whose needs include `NeedTranscript`,
  `NeedShots` or `NeedVisualIndex`, minus `steady-shots` (see "Spec deviation"). The seed is the one
  `app/IdeaSource.cpp` gives its generator. The session starts with one sequence as a new Simple project does on the
  desktop (copy how `SimpleMode`/`EditorState` make it; move that into `core/` only if it is more than a few lines,
  and then the desktop calls it too).

- [ ] **Step 1: Write the failing tests** in `web/tests/engine.test.mjs` (`node --test`, loads
  `web/engine-build/montage_web.js`):
  - `adds a still and a song and offers ideas`: add a 1920 x 1080 still as 64 x 36 frames (one frame) and 30 s of
    synthetic 120 bpm clicks as `setSound`; `analyse` both; `ideas(3)` returns 1–3 ideas, every `recipe` in the
    allowed list, none `steady-shots`.
  - `edit and undo round trip`: `edit({op:"add", media, index:0})` twice, `edit({op:"move", clip, index:0})`,
    `undo()` twice: `sequence().rows.story` is back to one clip; `redo()` gives two.
  - `bad edit is refused`: `edit({op:"trim", clip: 999})` returns `ok:false`, history unchanged.
  - `preferences round trip`: `dismissIdea(key, 1)`, `preferences()` has it, a new `Session` with
    `setPreferences` does not offer that idea again.
  - `analysis of an unreadable file fails plainly`: `analyse` on a video with facts but no frames gives
    `failed.cuts == "Its pictures could not be read"`.
  - `frames dropped after analysis`: after `analyse`, held bytes for a 10 s 30 fps video are ≤ `41 * 64*36*4`.
- [ ] **Step 2: Run** `scripts/build-web.sh && node --test web/tests/`. Expected: FAIL (`Session` not exported).
- [ ] **Step 3: Implement** `Session` and `Bindings.cpp`.
- [ ] **Step 4: Run.** Expected: all pass.
- [ ] **Step 5: Commit** `git commit -s -m "web: a session of Simple mode for the page"`.

### Task 7: Ideas match the desktop (parity test)

**Files:**
- Create: `web/engine/parity/ideas_dump.cpp`, `web/tests/parity.test.mjs`
- Modify: `tests/CMakeLists.txt` (a native `ideas_dump` executable from the same source, linked to `montage_engine`,
  and a ctest `ideas_parity_native` that runs it and compares with `tests/data/ideas/expected-ideas.json`),
  `web/engine/CMakeLists.txt` (an `ideas_dump` node build with `--embed-file tests/data/ideas@/data/ideas`)

**Interfaces:**
- `ideas_dump <fixtures dir>` prints `[{fixture, ideas:[{recipe, seconds, why}]}]` for holiday, interview and tiny,
  built with `tests/IdeaHarness.h` and `IdeaGenerator(builtinRecipes(), 1).first(material)`, as the spike did.
- `tests/data/ideas/expected-ideas.json` is written once from the native build and committed.

- [ ] **Step 1: Write the failing test** `parity.test.mjs`: runs `node web/engine-build/ideas_dump.js /data/ideas`
  and `deepStrictEqual`s its output with `expected-ideas.json`.
- [ ] **Step 2: Run.** Expected: FAIL (no dump).
- [ ] **Step 3: Implement** the dump and both builds; generate `expected-ideas.json` from the native one and check it
  by eye against the spike's result (holiday: Best moments ×2 and Cut to the music; interview, tiny: Best moments ×3).
- [ ] **Step 4: Run** `ctest --test-dir build -R ideas_parity_native` and `node --test web/tests/parity.test.mjs`.
  Expected: both PASS.
- [ ] **Step 5: Commit** `git commit -s -m "web: the browser's ideas checked against the desktop's"`.

### Task 8: The page shell and the worker

**Files:**
- Create: `web/index.html`, `web/beta/index.html` (the same page; the beta path adds the report form, Task 14),
  `web/style.css`, `web/app.js`, `web/worker.js`, `web/engine-client.js`
- Test: `scripts/verify-web.mjs` (Puppeteer; grows with each page task)

**Interfaces:**
- `worker.js` loads `MontageEngine()` once, holds one `Session`, and answers `{id, method, args}` messages with
  `{id, result}` or `{id, error}`; transfers typed arrays.
- `engine-client.js` exports `class Engine { static async start(): Engine; call(method, ...args): Promise<any> }`.
- Preferences: `app.js` reads `localStorage["montage.ideas"]` at start and calls `setPreferences`; writes
  `preferences()` after every use/dismiss/adjust. Every `localStorage` access is wrapped so blocked storage only
  means nothing persists.
- Layout and words as the desktop's Simple mode (`src/app/SimpleMode.h`, `docs/getting-started.md`,
  `docs/manual/pictures/simple.jpg`): media tiles with "Add photos, videos and music", player, story row, three Ideas
  cards, the Export button. Dark theme colours copied from the desktop style sheet. The banner, always visible:
  "A rudimentary preview of Montage's Simple mode. Your files stay on your computer." with a "What's missing" link
  opening a short list (Full mode; the AI models and the ideas that need them: the story from what is said, themes,
  vertical shorts, Trim pauses; Steady shaky shots; saving between visits; the desktop's export settings), and links
  to the `beta` release and the getting-started guide.
- Under 900 px wide, or without `VideoEncoder`/`VideoDecoder`/`AudioDecoder` or `WebAssembly`, the page shows one
  message saying which browsers work and links to the downloads instead of the editor.

- [ ] **Step 1: Write the failing checks** in `verify-web.mjs` (serves `web/` with a small static server, opens
  headless Chromium): `page loads with no console errors`; `engine answers` (`Engine.start()` then
  `call("sequence")` has `rows.story` empty); `banner says rudimentary` (the banner text contains "rudimentary
  preview" and the "What's missing" list names "Steady shaky shots"); `small window shows the message` (viewport 600 px);
  `blocked storage still works` (page opened with `localStorage` throwing: no uncaught error).
- [ ] **Step 2: Run** `node scripts/verify-web.mjs`. Expected: FAIL.
- [ ] **Step 3: Implement.** Every control is a `<button>` or has a role and an accessible name.
- [ ] **Step 4: Run.** Expected: PASS.
- [ ] **Step 5: Commit** `git commit -s -m "web: the Simple mode page and its engine worker"`.

### Task 9: Adding media and analysing it in the browser

**Files:**
- Create: `web/media/decode.js`, `web/media/analyse.js`, `web/ui/tiles.js`, `web/vendor/mediabunny.mjs`,
  `web/vendor/LICENSES.md`, `web/tests/fixtures/` (small CC0 or generated clips: 3 s H.264 MP4 with sound, a JPEG,
  a 25 s MP3, a broken file)
- Modify: `web/app.js`, `scripts/verify-web.mjs`

**Interfaces:**
- `decode.js`: `probe(file): {kind, duration, width, height, fps, hasAudio} | {error}`;
  `frames(file, onChunk(times: Float64Array, rgba: Uint8Array))` decodes every frame at 64 x 36 (Mediabunny
  `CanvasSink`, or `VideoSampleSink` + `OffscreenCanvas`), in chunks of about 1 s; `sound(file): Float32Array`
  stereo 48 kHz (Mediabunny `AudioSampleSink`; `decodeAudioData` for audio-only files). A still is one frame.
- `analyse.js`: per added file, in order: `addMedia` → frames → `setSound` → `analyse`; tile progress 0–1; ideas
  that need nothing are asked for first, and the Ideas cards refresh as each file finishes, as the desktop does.
- Files are read with `File` objects only; `path` in the engine is a made-up `"/media/<n>/<name>"`.
- A file that cannot be probed or decoded shows the reason on its tile ("This browser can't read HEVC video",
  "This file can't be read") and is not added to the engine.
- The starter pack: `scripts/build-web.sh` copies `src/resources/starter` to `web/starter/`; a "Use sample music"
  link on the tiles adds a starter track as if picked.

- [ ] **Step 1: Write the failing checks**: `adds a video, a photo and music` (file chooser with the fixtures: three
  tiles, each analysed within 30 s, then three Ideas cards); `broken file is named` (its tile shows a reason, the
  other tiles still work, no console error); `long file stays responsive` (a generated 10-minute 640 x 360 clip:
  the page answers a click within 200 ms during analysis, and the worker's `bytesHeld` stays under 200 MB).
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.** Pin the Mediabunny version in `LICENSES.md` with its MPL-2.0 licence text link.
- [ ] **Step 4: Run.** Expected: PASS.
- [ ] **Step 5: Commit** `git commit -s -m "web: add media and analyse it in the browser"`.

### Task 10: Ideas cards and the story row

**Files:**
- Create: `web/ui/ideas.js`, `web/ui/story.js`
- Modify: `web/app.js`, `scripts/verify-web.mjs`

**Interfaces:**
- Ideas cards: Play (plays `previewIdea` in the player, Task 11), Use this (`useIdea`), Not this (the desktop's
  reasons list, as check boxes, → `dismissIdea` with the bit mask), Adjust (length, shape, pace, order, music →
  `adjustIdea`); Left/Right go through ideas already shown.
- Story row: rows for story, music, voice, titles; drag to reorder (`move`), edge drag to trim (`trim`), S to split at
  the playhead (`split`), Delete (`remove`), the per-clip panel (volume, speed half/normal/double, fit or fill, fade
  in/out, cut or dissolve, title text); Ctrl/Cmd+Z `undo`, Shift+Ctrl/Cmd+Z `redo`. Every change is one `edit` call;
  the row redraws from the returned `sequence()`.
- `beforeunload` warns whenever `rows.story` is not empty.
- "Forget my idea preferences" (in the page's small menu) calls `forgetPreferences` and removes
  `localStorage["montage.ideas"]`.

- [ ] **Step 1: Write the failing checks**: `use an idea fills the story row`; `not this with a reason brings a new
  idea and it is remembered after reload`; `split, reorder and undo` (S at mid-clip gives two clips; drag the second
  first; Ctrl+Z twice gives one clip); `leave warning` (a `beforeunload` dialog appears once clips exist);
  `keyboard only` (Tab reaches every card button and story clip; each has an accessible name).
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run.** Expected: PASS.
- [ ] **Step 5: Commit** `git commit -s -m "web: ideas cards and the story row"`.

### Task 11: The player, with the engine's titles

**Files:**
- Create: `web/ui/player.js`
- Modify: `web/engine/Session.cpp` (`titleImage`), `web/app.js`, `scripts/verify-web.mjs`, `web/tests/engine.test.mjs`

**Interfaces:**
- `class Player { constructor(canvas); load(sequenceJson, files); play(); pause(); seek(seconds); onTime(cb) }` draws
  to a canvas from pooled `<video>`/`<audio>` elements clip by clip, fit or fill, speed, fades, dissolves, and title
  images; scrub bar and full screen; Space plays and pauses. It may drop frames; sound stays in sync within 1 frame.
- `titleImage` renders the title clip with the engine's title renderer through `QPainter` into a `QImage`. First
  check it works in the worker (Qt Gui fonts without a `QGuiApplication`); if it cannot, start a
  `QGuiApplication` with the `offscreen` or `minimal` platform if the wasm kit has one. If neither works, stop and
  report to the owner before drawing titles in JavaScript (that would change a design decision).

- [ ] **Step 1: Write the failing tests**: engine test `title image has the text's pixels` (a title "Hello" at
  320 x 180: some pixels opaque, the centre row not all transparent); page check `play shows frames and moves the
  playhead` (after 1 s of play, `currentTime` ≥ 0.8 and the canvas is not all black); `sync` (the fixture's click and
  flash stay within 1/30 s: compare the audio element's `currentTime` with the drawn clip time).
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run.** Expected: PASS.
- [ ] **Step 5: Commit** `git commit -s -m "web: the player, with titles drawn by the engine"`.

### Task 12: Export

**Files:**
- Create: `web/export/export.js`, `web/export/mix.js`
- Modify: `web/app.js`, `scripts/verify-web.mjs`

**Interfaces:**
- `exportVideo({sequence, files, shape: "phone"|"wide"|"square", onProgress, signal}): Promise<Blob>`: frames
  drawn on an `OffscreenCanvas` at 1080 x 1920, 1920 x 1080 or 1080 x 1080 from WebCodecs-decoded source frames
  (frame-accurate, via Mediabunny `VideoSampleSink`), with fit/fill, speed, fades, dissolves and `titleImage`s;
  encoded with `VideoEncoder` (`avc1.640028`, 8 Mbit/s) and `AudioEncoder` (`mp4a.40.2`, 192 kbit/s) into MP4 with
  Mediabunny's muxer; where `VideoEncoder.isConfigSupported` or the AAC check fails, VP9 + Opus into WebM.
- Phone framing: the engine's `media/Reframe` through a `Session.reframe(clipId)` method returning crop centres over
  time; centred when it has nothing to go on.
- `mix.js`: `mixSequence(sequence, files): Float32Array` stereo 48 kHz from an `OfflineAudioContext` (volumes, fades,
  music under the cut), then `measureLoudness` in the engine and one gain to -14 LUFS; if the true peak would pass
  -1 dBTP the gain is lowered to keep it at -1 dBTP (no limiter in the first version).
- Progress and Cancel show; Cancel aborts through `signal`, closes encoders and decoders, and downloads nothing. The
  file name is `Montage <shape> <yyyy-mm-dd>.mp4` (or `.webm`).

- [ ] **Step 1: Write the failing checks**: `phone export decodes` (3-clip cut → MP4; decode it back with
  Mediabunny in the page: 1080 x 1920, length within 1 frame of the cut, has sound); `loudness levelled` (measure the
  exported sound with the engine: -14 ± 0.5 LUFS, true peak ≤ -1 dBTP); `cancel leaves nothing` (Cancel at 30 %: no
  download event, no encoder left in `configured` state, no console error); `hidden tab keeps exporting`
  (`document.visibilityState` forced hidden mid-export: export still finishes).
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run.** Expected: PASS.
- [ ] **Step 5: Commit** `git commit -s -m "web: export in one step"`.

### Task 13: Size budget and the web workflow

**Files:**
- Create: `.github/workflows/web.yml`, `web/size-budget.json`
- Modify: `scripts/build-web.sh` (prints the gzip size of `montage_web.wasm` + `.js`)

**Interfaces:**
- `web/size-budget.json`: `{"gzipBytes": N}` with N = first optimised measurement + 15 %, rounded up to 0.5 MB.
- `web.yml` runs on pull requests touching `src/core/**`, `src/media/**`, `src/render/**`, `web/**`,
  `server/reports/**`, `scripts/build-web.sh`: installs Qt 6.8.3 wasm + host with `aqtinstall` and emsdk 3.1.56
  (cached), runs `scripts/build-web.sh`, `node web/engine-build/engine_tests.js`, `node --test web/tests/`,
  `node scripts/verify-web.mjs`, `node --test server/reports/`, and fails when the gzip size passes the budget.

- [ ] **Step 1:** Measure, write `size-budget.json`, and add a deliberate check: temporarily set the budget to 1
  byte, run the size step locally, see it fail; restore.
- [ ] **Step 2:** Push the branch and open a draft PR; Expected: `web` workflow green, and the native CI unchanged
  and green.
- [ ] **Step 3: Commit** `git commit -s -m "web: workflow and size budget"`.

### Task 14: Tester reports

**Files:**
- Create: `server/reports/` (from Toys' `server/reports/`: `relay.mjs`, `reports.mjs`, `reports.test.mjs`,
  `Dockerfile`), `web/ui/report.js`, `scripts/deploy-report-relay.py` (from Toys')
- Modify: `web/beta/index.html`, `scripts/verify-web.mjs`

**Interfaces:**
- Relay changes from Toys: setup lines must start with `MONTAGE `; `source` is `web`; subject
  `Montage web preview: <first line>`; `ALLOWED_ORIGIN` default `https://montage.simonlowes.cloud`; limits and
  per-address rate limiting kept. Environment `REPORT_TO`, `REPORT_FROM`, `RESEND_API_KEY` reused from the existing
  relay app on Dokploy (read by the deploy script, never written to the repo).
- The form ("Tell us what you found"): what happened, what you expected, optional reply address, Send. It posts
  `{kind:"bug", source:"web", description, details, replyTo}` to `https://reports.montage.simonlowes.cloud/v1/report`.
  `details` is `MONTAGE web <build> / <browser> <version> / <os>` and one line per added file type with counts
  ("3 video (h264), 1 audio (mp3)"): no names, frames or sound. The form says exactly that under the Send button.

- [ ] **Step 1: Write the failing tests**: in `reports.test.mjs`, `rejects a report without MONTAGE details` and
  `builds the Montage subject`; page check `report form sends only counts` (intercept the POST: body has no file
  name of the fixtures, `details` starts with `MONTAGE web`).
- [ ] **Step 2: Run** `node --test server/reports/` and `node scripts/verify-web.mjs`. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run.** Expected: PASS.
- [ ] **Step 5: Commit** `git commit -s -m "web: tester reports by email, as Toys sends them"`.

### Task 15: Image, nginx and deployment

**Files:**
- Create: `Dockerfile.web`, `deploy/nginx-web.conf`, `scripts/deploy-web.py`
- Modify: `README.md` (a "Try Simple mode in your browser" line once live), `docs/getting-started.md` (the same)

**Interfaces:**
- `Dockerfile.web`: stage 1 from `emscripten/emsdk:3.1.56` installs Qt 6.8.3 wasm + host with aqtinstall and runs
  `scripts/build-web.sh --out /out`; stage 2 `nginx:alpine` copies `web/` and `/out`. Port 80.
- `nginx-web.conf`: `application/wasm` type; `Cache-Control: no-cache` for `*.html`; one year `immutable` for hashed
  files (the build names the module `montage_web.<hash>.wasm`); `Content-Security-Policy: default-src 'self';
  connect-src 'self' https://reports.montage.simonlowes.cloud; worker-src 'self' blob:; script-src 'self'
  'wasm-unsafe-eval'; img-src 'self' blob: data:; media-src 'self' blob:`; the beta page at an unlisted path (a
  random 5-character path like Toys' `/b/t9k4m`, chosen at deploy and given to the owner, not committed in docs).
- `deploy-web.py`: creates or updates the Dokploy applications `montage-web` (builder Dockerfile, `Dockerfile.web`)
  and `montage-reports` (`server/reports/Dockerfile`) through the Dokploy API with `$DOKPLOY_API_KEY`, and the DNS
  records `montage` and `reports.montage` through Cloudflare with `$CLOUDFLARE_API_TOKEN_TOYS`, as Toys' scripts do.

- [ ] **Step 1:** `docker build -f Dockerfile.web -t montage-web .` and run it; `node scripts/verify-web.mjs
  --url http://127.0.0.1:8080` Expected: PASS against the container, response headers as above (`curl -I`).
- [ ] **Step 2:** Merge the PR after the owner's review, then run `scripts/deploy-web.py`. Expected: both apps
  healthy; `verify-web.mjs --url https://montage.simonlowes.cloud/<beta path>` PASS; a test report reaches the
  owner's inbox.
- [ ] **Step 3: Commit** the README and guide lines; `git commit -s -m "docs: the browser preview"`.
