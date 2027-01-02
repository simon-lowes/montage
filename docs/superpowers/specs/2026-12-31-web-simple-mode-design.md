# Simple mode in the browser: a preview for beta testers

Date: 2026-12-31. Status: draft for approval.

## Intent

Beta testers should be able to try Montage before downloading anything: open a web page, drop in their own clips and
music, get Ideas, change the story row and export a video. That works the way the Toys Web Studio works for Toys. The
page is Simple mode, the view made for people who just want to make a video, and it is the same Montage underneath:
the Ideas come from Montage's own C++ code, compiled to WebAssembly, not from a lookalike.

Why: the desktop downloads are large (200 to 300 MB) and unsigned, so opening them takes extra steps on macOS and
Windows. A page that runs in the browser lets someone see what Montage does in a minute, and lets the beta collect
feedback on Simple mode and its Ideas from people who would never install a beta. The page points to the desktop
download for everything else.

## Goals

- A tester opens the page, adds their own videos, photos and music (file picker or drag and drop), and sees Simple
  mode: media tiles, one player, the story row, and the Ideas cards.
- Ideas are made by Montage's real idea generator and recipes (`core/IdeaGenerator`, `core/Recipe`,
  `render/CutRecipes`, `render/PolishRecipes`) compiled to WebAssembly. Given the same material and seed, the page
  offers the same ideas the desktop app would.
- The Ideas that need no model work: Best moments, Cut to the music, and the polish ideas that need no transcript
  (Level the sound, Lower music under speech, Steady shaky shots, Brighten dark shots, Add a title, Fade in and out,
  Shorten). Use this / Not this (with reasons) / Adjust work as on the desktop; what is learned stays in that browser.
- The story row works: reorder, trim, split at the playhead, delete, the per-clip settings Simple mode has (volume,
  speed, fit or fill, fades, cut or dissolve), one step of undo at a time (Ctrl/Cmd+Z, Shift+Ctrl/Cmd+Z).
- Export in one step: Phone (9:16), Widescreen (16:9) or Square, up to 1920 x 1080, loudness levelled to -14 LUFS,
  as MP4 (H.264 + AAC), WebM (VP9 + Opus) where the browser cannot make MP4.
- Nothing leaves the tester's computer. No upload, no account, no analytics, no cookies.
- Hosted like Toys: a Docker image (nginx serving static files) deployed on the Dokploy panel, with the beta page at an
  unlisted address.

## Non-goals (for this first version)

- Full mode in the browser. The page links to the desktop download for it.
- The optional AI models (speech to text, shot descriptions, visual search, upscaling and so on). So the ideas that
  need them (the story from what is said, a theme, a vertical short, Trim pauses) are not offered. Adding them later
  with browser versions of the models is possible and out of scope here.
- Saving a project between visits. The session lives in the tab; closing it warns first. (Exporting the project for
  the desktop app is a possible later step, see "Left open".)
- Phones. It needs a desktop or laptop browser; on a small screen the page says so and links to the downloads.
- Matching the desktop's export quality settings, codecs or colour management. It is a preview.

## Anti-goals (a failure even if it works)

- Any change to how the desktop app behaves, looks or saves projects. Engine changes made for the web build must leave
  the native build's results byte-for-byte the same, proven by the existing tests.
- A second copy of the idea logic in JavaScript. The idea and recipe code exists once, in C++.
- Sending footage, music, project data or usage data anywhere.
- A page that looks finished but quietly does less: a recipe that cannot run in the browser is left out of the list,
  never shown and then failed.

## What the spike showed (31 Dec 2026)

A throwaway build (Qt 6.8.3 for WebAssembly, single-threaded, Emscripten 3.1.56) compiled the Ideas code and
everything it links to:

- 43 of Montage's own source files compile for the browser unchanged, among them `core/Model`, `core/EditOps`,
  `core/ProjectIO`, `core/ProposedEdit`, `core/StoredAnalysis`, `media/Beats`, `render/Highlights`, `render/Shorts` and
  both recipe files. They need Qt Core and Qt Gui only (Qt Gui for `QImage`/`QColor`, which Qt's browser build has).
- Six files cannot go in, because they need native libraries: `media/Decoder` and `media/FrameTiming` (FFmpeg),
  `media/Loudness` (FFmpeg's FFT), `media/MotionData` (FFmpeg), `media/VisualSearch` (ONNX Runtime) and `render/Ofx`
  (external processes). About 28 functions from them were replaced with "not available here" stand-ins.
- On the three idea test fixtures (`tests/data/ideas`: holiday, interview, tiny), the WebAssembly build and a native
  build of the same code gave identical ideas (recipe, length and the line on why), in 0.35 s for all three under
  Node.
- The unoptimised module is 24.7 MB; an optimised (`-Oz`, `wasm-opt`) and compressed one should be a few MB. To be
  measured.
- Four recipes read footage themselves through `VideoDecoder` or `decodeAudio*`: Level the sound, Lower music under
  speech, Steady shaky shots and Brighten dark shots (`render/PolishRecipes.cpp`). In the spike they would hit a
  stand-in. This is the main engine change (below).

## Approaches considered

1. **Montage's real Ideas code in WebAssembly, behind a web page (chosen).** The browser decodes media and renders
   the export; the idea generator, recipes, edit operations and the analysis maths are Montage's C++. Ideas match the
   desktop, and a fix in the engine fixes both. Costs: a WebAssembly build of part of the engine, and a seam so the
   footage-reading recipes and the analyses can be fed by the browser.
2. **A separate web version with the rules rewritten in JavaScript.** Faster and smaller, but the two copies drift
   and testers would be judging a lookalike. Rejected: it works against why the preview exists.
3. **The whole desktop app compiled for the browser (Qt Widgets, FFmpeg, ONNX).** Far too large, and much of it
   (FFmpeg with its codecs, ONNX) does not build for the browser in a usable form. Rejected.
4. **Montage running on a server, streamed to the browser.** Needs uploads, which breaks "nothing leaves your
   computer", and costs money to run. Rejected.

## How it is built

### 1. The engine for the browser (`montage_web`)

- A new CMake target in the Montage repository, built only with a Qt for WebAssembly kit (`-DMONTAGE_WEB=ON`, or a
  separate small CMake project under `web/engine/` that lists the engine files it takes; builder's call). It compiles
  the file set the spike found, plus whatever the analysis and seam below need. It links Qt Core and Qt Gui, nothing
  else, and fails the link on any undefined symbol (`-sERROR_ON_UNDEFINED_SYMBOLS=1`; the spike left a few
  unreachable ones undefined, the real build must not).
- Qt version: 6.8 LTS for WebAssembly (single-threaded), with the Emscripten version Qt names for it. The native
  build stays on what it uses now. Code compiled for the web must build with both.
- The six native-only files are not compiled. Instead of the spike's stand-ins, each is handled one of two ways:
  - **Split**: the part that is plain maths moves to a file of its own that both builds use. `media/Loudness`: the
    BS.1770 meter and `measureLoudness` move out, with a small FFT of their own or the one Montage already has for the
    web, so that FFmpeg's FFT stays only in the native part. The native results must not change.
  - **Seam** (below) for reading media.
  - **Left out, with a web stand-in that says so**: `VisualSearch` (`visualSearchAvailable()` false), `MotionData`
    (no gyro data), `Ofx` (no OFX plugins). Each stand-in lives in `web/engine/` and is built only for the web.
- The module is exposed to JavaScript through Emscripten's embind (or a small C API; builder's call), as a handful of
  calls: create a session, add a media item with its facts (kind, duration, size, frame rate, has sound), store an
  analysis result for an item, get the next ideas, use / dismiss / adjust an idea, apply a story-row edit, undo and
  redo, read the sequence as a plain list of clips for the player and the exporter, and export and import the idea
  preferences. Everything crosses as JSON or typed arrays.
- Story-row edits are the desktop's own: `core/SimpleStory` (`montage::simple`) already turns every story-row action
  (reorder with the gap closing, the swap of a music, voice or title clip dropped on another, trim, split, delete, the
  per-clip settings) into `core/EditOps` edits, and tells a cut Simple cannot show (`tooComplex`). The web build
  compiles it and the page only calls it. Undo and redo are `core/History`, one step per action, as `app/EditorState`
  makes them on the desktop. No edit rule is written in JavaScript.
- The starter pack (`src/resources/starter`, 928 KB of CC0 music and sound effects with `starter.json`, read by
  `core/StarterPack`) is served with the page, so a tester without music of their own can still get Cut to the music.
- Titles in the player and the export are drawn by the engine (`render/IdeaTitles` and the title renderer, through
  Qt Gui's `QPainter` into an image handed to the page), so they look as they do on the desktop. If that proves too
  slow for playback, the player may draw them on the canvas and the export keep the engine's (builder's call).
- Preferences (`IdeaPreferences`) and the dismissed store are kept in the browser's `localStorage` through Qt's
  WebAssembly `QSettings` (which already maps to it when the page allows storage). "Forget my idea preferences" clears
  them.
- Single-threaded. Idea generation and analysis run in a Web Worker that loads the module, so the page never freezes;
  the page talks to the worker by messages.

### 2. The seam for reading media

The recipes and analyses that read footage today call `VideoDecoder` and `decodeAudio*` directly. They get a small
interface for "give me this file's frames/sound", with the FFmpeg implementation as the native default and a browser
implementation in the web build:

- **Frames**: a picture of a given item at a given time, at a small size (the recipes ask for 64 x 36 to about
  320 x 180). In the browser these come from frames the page decoded earlier and handed to the worker (see Analysis),
  cached per item at the analysis step; a request between cached frames takes the nearest.
- **Sound**: an item's sound as mono or stereo float samples at a given rate, in blocks. In the browser the page
  decodes the file's sound once (Web Audio `decodeAudioData`, or WebCodecs' `AudioDecoder` for long files) and passes
  the samples to the worker.

Native behaviour must not change: the native path keeps calling FFmpeg exactly as now, and the full native test suite
passes unchanged. The four footage-reading polish recipes, `render/Highlights`' sound and motion scores and the scene
cut detection are moved onto the seam.

### 3. Analysis in the browser

When a file is added, the page works out what Simple mode's background analysis works out on the desktop, and stores
it with the item as `StoredAnalysis`:

- Sound: decoded once; the engine computes the loudness curve, the integrated loudness (LUFS) and, for music files,
  the beat grid (`media/Beats::detectBeats`, which already takes samples).
- Pictures: the page samples small frames (about 4 a second at 160 x 90) by decoding the file (WebCodecs
  `VideoDecoder` with a demuxer, or `<video>` with `requestVideoFrameCallback`; builder's call) and hands them to the
  engine, which computes the movement curve and the scene cuts with Montage's own code through the seam.
- Progress shows on each tile, the ideas that need nothing appear first, and the rest join as analysis finishes, as
  on the desktop.

### 4. The web page

- Plain HTML, CSS and JavaScript (ES modules), no framework and no build step, the same as Toys' `web/`. A small
  number of well-known libraries may be vendored where they clearly save work (an MP4/WebM demuxer and muxer, for
  instance). Each is listed with its licence, and must be GPL-3.0-compatible.
- Layout and words follow the desktop's Simple mode (`src/app/SimpleMode.h`, `docs/getting-started.md`): media tiles
  with "Add photos, videos and music", the player with play, a scrub bar and full screen, the story row with rows for
  music, voice and titles, the three Ideas cards with Play, Use this, Not this and Adjust, and the one Export button
  with its three shapes. Look and spacing match the desktop app's dark theme. The `simple.jpg` screenshot in
  `docs/manual/pictures/` is the reference.
- Player: plays the current sequence (or an idea's plan, without touching the cut) by scheduling the source `<video>`
  and `<audio>` elements clip by clip and drawing to a canvas, with titles, fades and dissolves drawn on it. It is a
  preview player: dropping frames is acceptable, drifting out of sync with the sound is not.
- Keyboard: Space play/pause, Left/Right through the ideas already shown (as on the desktop), Delete, S to split,
  Ctrl/Cmd+Z undo.
- A short banner says what it is, plainly as a rudimentary version: "A rudimentary preview of Montage's Simple
  mode. Your files stay on your computer." A "What's missing" link beside it lists what the desktop app has and this
  page does not (Full mode, the AI models and the ideas that need them, Steady shaky shots, saving between visits,
  the desktop's export settings). It links to the desktop downloads (the `beta` release) and to the getting-started
  guide.
- A "Tell us what you found" form, the same way Toys does it: a short form on the page (what happened, what was
  expected, an optional reply address) posts to a small report relay deployed on Dokploy, which emails the owner
  through Resend. The relay reuses the existing `REPORT_TO`, `REPORT_FROM` and `RESEND_API_KEY` settings, accepts
  only small text reports from the preview's own origin, and limits how often one address can send. Testers need no
  account. The report carries the browser name and version and the page's build, and nothing about the tester's
  files except counts and formats (no names, no frames, no sound); the form says so.
- Accessible: every control reachable by keyboard and named for screen readers, as the desktop's Simple mode is
  (`Accessibility.h`).

### 5. Export

- The page renders the sequence frame by frame onto a canvas at the chosen shape and size: each clip's frames decoded
  with WebCodecs, fit or fill, speed, titles, fades and dissolves; a Phone export frames on what matters the way the
  desktop does (`media/Reframe` runs in the engine; when it has nothing to go on, centred).
- Sound is mixed in an `OfflineAudioContext` (volumes, fades, music under the cut), then levelled to -14 LUFS with the
  engine's meter.
- Encoded with WebCodecs (`VideoEncoder` H.264, `AudioEncoder` AAC) and muxed to MP4; where the browser cannot encode
  H.264 or AAC, VP9 and Opus into WebM. Progress and Cancel show, and the file is saved with the browser's download.

### 6. Browsers

Current Chrome, Edge, Firefox and Safari on desktop (WebCodecs and WebAssembly are in all four). On a browser without
WebCodecs the page says which browsers work instead of failing part way. Formats follow what the browser can decode:
phone MP4/MOV (H.264, HEVC where the system supports it), MP3, AAC, WAV, JPEG, PNG. A file the browser cannot decode
is named on its tile with a plain reason.

### 7. Where it lives, how it is built and tested

- In the Montage repository: `web/` (the page), `web/engine/` (the web-only engine files and the JavaScript binding),
  `scripts/build-web.sh` (builds the module with the Qt WebAssembly kit, as Toys' `scripts/build-wasm.sh` does),
  `Dockerfile.web` and `deploy/nginx-web.conf`.
- The Docker image builds the module in an Emscripten + Qt for WebAssembly stage and serves `web/` with nginx, with
  the headers WebAssembly and workers need (`application/wasm`, long cache for hashed files, no caching for
  `index.html`). The beta page is served under an unlisted path, as Toys does.
- Tests:
  - Native: the existing test suites pass unchanged; the seam and the loudness split get tests of their own.
  - Parity: a test runs the idea fixtures through the WebAssembly module under Node and through the native build, and
    fails on any difference in the ideas offered.
  - Browser end to end: headless Chromium (Playwright, or Puppeteer as Toys' `verify-web-audio.mjs` uses) loads the
    page, adds small sample files, waits for analysis, checks three ideas appear, uses one, splits and reorders a
    clip, exports a short Phone video, and checks the file decodes to the expected size and length, with no console
    errors.
  - A GitHub Actions workflow runs the web build, the parity test and the end-to-end test on pull requests that touch
    the engine or `web/`, and checks the module's compressed size stays under a set budget.
- Deploy: a Dokploy application from `Dockerfile.web`, as Toys is deployed. Proposed address:
  `montage.simonlowes.cloud`, with the beta page at an unlisted path. DNS through the existing Cloudflare zone.

## Decided

- Option A: the real Ideas code in WebAssembly, behind a web page (owner's pick).
- Testers use their own clips and export a real video (owner's pick, over a guided tour with sample clips).
- Files stay on the tester's computer; hosted like Toys on Dokploy with an unlisted beta page; the page links to the
  desktop download (proposed, not objected to).
- The desktop builds stay unsigned for now; the web preview does not change that.
- Steady shaky shots is left out of the first version (it reads every frame); the page says it is a rudimentary
  preview and lists what is missing (owner's call, 31 Dec 2026).
- Tester feedback goes through a Toys-style report form and relay that emails the owner (owner's pick, over a GitHub
  issue template or a plain email link).

## My calls (the owner can overturn any)

- No AI models in the first version; the ideas that need them are not offered.
- No saving between visits; a warning before closing a tab with work in it.
- Desktop and laptop browsers only.
- Qt 6.8 LTS for the web build, single-threaded, in a Web Worker.
- Plain HTML/CSS/JS with no framework, as Toys.
- `montage.simonlowes.cloud` as the address.

## Left to the builder

- Whether `montage_web` is a CMake option of the main build or a separate small CMake project.
- embind or a C API for the JavaScript binding.
- How frames are decoded for analysis and export (WebCodecs with a demuxer library, or `<video>` elements), as long
  as export is frame-accurate.
- Which demuxer/muxer library, if any, within the licence rule.
- The size budget's number, once the first optimised build is measured.
- Whether the preview's reports go to the existing Toys relay (with the preview's origin added and a "Montage" tag in
  the subject) or to a Montage copy of it; either way the owner's inbox and Resend settings are reused.

## Left open (later, not in this version)

- Browser versions of the models (speech to text first), which would bring the story, theme and vertical ideas and
  Trim pauses.
- "Open in Montage": saving the web session as a Montage project file the desktop app opens (the engine's
  `core/ProjectIO` already compiles for the web), with the media relinked on the desktop.
- Saving the session in the browser between visits.
