# Known issues

What this beta of Montage does not do yet, or does only in part, as each part of it was finished. Issues that
concern other companies' products (cameras, cards, services) are left out here; the project's PROGRESS.md has
them all. Anything else that goes wrong: see the release notes for how to report it.

296 issues in all.

## Phase 2: rival the market leaders

- **5. Caption tracks**
  - roll-up and paint-on 608, CEA-708, and captions following ripple edits.
- **9. Shape masks and HSL qualifier**
  - bezier masks, and tracking (#16).

## Phase 5

- **8. Lens-profile correction**
  - DNG opcode lists (WarpRectilinear, FixVignetteRadial) for camera raw stills, and the lens centre offsets lensfun's format allows (one lens uses them).
- **10. Node-based grade graph**
  - the graph on the GPU (it runs on the processor, as colour groups do); graphs for colour groups' pre and post grades; splitter and combiner nodes, compound nodes, alpha outputs, external mattes and a colour space per node; node thumbnails
- **11. Python scripting next to Lua**
  - Python embedded in Montage (no Python installed means no Python scripts); a virtual environment per script; the editor's Python syntax highlighting and completion; asynchronous tool calls.
- **12. Remote render nodes driven by `montage-cli`**
  - splitting one export across nodes (segments joined after); per-node limits on what they render (codec, GPU); a node as a service at start-up (`montage-cli node` under launchd, systemd or a Windows service, by hand); notifications when jobs end; clearing leftovers of a sender or remover that crashed mid-way (`.incoming-*`, `.removed-*` folders nodes ignore).
- **14. 3D camera tracking**
  - zooms (one focal length per shot); lens distortion (correct it first with Lens Correction); masking out moving things before solving (they are dropped as outliers); planar scenes (a homography solve); a 3D view of the scene; placing anything but flat titles (3D models, shadows); a solve on the render farm.
- **15. OGraf graphics**
  - OGraf's real-time rendering for live output (the reference output plays the rendered frames); the `updateAction` sent when data is keyframed (data is one value per clip); custom actions from the Inspector (MCP's `actions` only); a graphic's own `goToTime` with audio; graphics that fetch from the network (refused, by design: a render is offline); a browser bundled with Montage; rendering only the frame shown while data is edited (the whole clip renders for each value); export says nothing of a graphic that cannot be drawn (it is transparent; the Inspector and MCP say why).

## Phase 6

- **1. GPU compositor and grade: decode upload, transform, blend modes, the colour effects, LUTs, colour-space and OCIO transforms and the grade graph on the GPU,…**
  - OCIO transforms (OCIO's own GPU shaders differ from its CPU processor in the last digits, so they would break the GPU-matches-CPU rule), depth, people and object masks, Refine Edges, Show Mask on an effect, HDR Palette, and the other effects on the GPU (each such clip is a CPU picture uploaded at the canvas's size); YUV decoded frames converted there (swscale still makes RGBA64); decoding straight into GPU memory (hardware-decoded frames come back to the CPU first); exports and Render In to Out on the GPU; speed measured on a real GPU (the cloud build has only llvmpipe, a software rasteriser slower than the CPU renderer, so "real time at 4K" is unverified); Vulkan.
- **2.**
  - dual ISO and focus pixel removal; checked against camera files (none in the cloud build; the bit packing was checked against FFmpeg's demuxer; 10 and 12-bit lossless levels are taken from RAWI as written, unchecked against real recordings).
- **3.**
  - checked against a real Hub and panels (none in the cloud build); unmanaged panel mode; HDR Palette, Curves and Colour Warper controls (only Color Correct's); modes beyond one.
- **4. Colour-page navigation: a clip thumbnail strip, a lightbox, and a stills gallery**
  - split-screen of several stills at once (one wipe); stills as half-float EXR for HDR comparison (PNGs are Rec.709); applying a still's grade as a new grade version; the strip's filters (by flag, colour group or graded) and marking which clips have grades; reordering clips from the lightbox.
- **5. HDR and SDR trim passes: one grade mastered in HDR, with per-target trims (SDR Rec.709 100 nits, HDR10 at 1000, 600 or 300 nits, HLG) by clip or scene, each…**
  - scene-wide trims across several shots other than Copy; the Program monitor showing master and a target side by side; Export Versions combining reframed shapes with trim passes; trims in nested sequences (the outer shot's applies to the whole picture); a target per output for the reference output and the viewer at once.
- **6.**
  - the listening gate in the live meter (it marks speech from the timeline only)
- **7. CEA-708 captions: native DTVCC services next to the 608 already embedded, 708 read back, MCC sidecars and 708 in broadcast MXF**
  - 708 inside broadcast MXF as a SMPTE ST 436 ANC track (FFmpeg 6.1 cannot write one); FFmpeg 8.0's MCC muxer (the in-house writer serves every FFmpeg); roll-up and paint-on 708 (Montage's captions are pop-on); services beyond 1 (a second language as service 2); a check against an outside 708 decoder (none in the build container: the 708 written is read back by Montage's own decoder).
- **9. Gamut tools: a CIE 1931/1976 chromaticity scope with Rec.709, P3 and Rec.2020 triangles, an out-of-gamut overlay, and ACES Reference Gamut Compression as an…**
  - during playback the overlay marks only frames whose delivered signal came with them (paused frames always; HDR and wide-gamut sequences render it when paused); a Rec.709 or sRGB sequence never has anything outside Rec.709 or P3 to mark.
- **13.**
  - deck control (RS-422 / VTR) and batch capture from a log; XDCAM HD422 (MPEG-2 4:2:2 in MXF); several sound devices at once; checked against real cameras and capture cards (none in the cloud build).

## Phase 7

- **1.**
  - a wavy line where a take's angle is off the speaker. (The two-up view, revisions and their colours, lines found again when a take is transcribed, notes per line and typing with live layout: Phase 23 item 3.)
- **2. Dialogue match: make ADR or a pickup sound like the production take, matching room reverb, a tonal match that follows the reference over time, and level,…**
  - room tone under the clip over MCP (it writes a file; the app does it); EQ keys on reversed or time-remapped clips (placed as if at their speed); the room's tail stops at the clip's end; a response file gets the Pre-Delay too (12 ms by default); the reference's own effects are not heard when measuring it (its clip volume is); true-stereo responses (each side is convolved with its own); octave decay estimates are coarser than ±15 % on speech that brings its own room (JFK's recording does).
- **3. Dialogue, music and effects separation: split a finished mix that has no stems into dialogue, music and effects**
  - the other languages' models (the authors trained English only for v2's release; their multilingual models are research checkpoints); slower than real time on a CPU (about 2.4 times, 4 cores; the GRUs are 90 % of it) with no GPU path of its own beyond ONNX Runtime's providers; music and effects are less exact than dialogue on real film mixes, and the model can call short or sparse speech effects (seen on synthetic material: a 3 s clip, or one quiet channel); hop 6 s, not the authors' 1 s.
- **6.**
  - a reading that is not a number dropped, and the readings integrated over each window on their own; lenses wider than about 127° (focal under 0.25 widths) refused, which keeps 360° cameras' data out, and 360° media (a projection set) refused up front; Cancel reaches the line-up and the lens refinement; a `.gcsv` readout running another way than top to bottom not used; smoothing three running means rather than a weighted mean per frame (linear in the clip's length, not quadratic); the Inspector reads only the path's header; MCP reports the data as used only when Camera Gyro is the method; CI keeps whichever sample clips downloaded; no other products named in the text.
- **7. Restoration: automatic dirt and dust removal, a dust-busting brush, vertical scratch removal, a tracked patch replacer, and clone or heal paint for rigs,…**
  - a planar (homography) tracker of its own for the patch (the mask's Track Mask region tracking moves and scales it); small objects moving fast can be taken for dirt (a mask keeps the effect off them); scratches that slant or wander; dirt on two frames running; marks and strokes placed through Stabilize, Lens Correction, Rolling Shutter or Reframe 360 (the overlay maps through the clip's transform only); in-between frames of slow motion are not cleaned.
- **8. Synthetic focus: click to focus, keyed rack focus or focus that follows a tracked face or object, aperture shapes (blade count and rotation, anamorphic…**
  - the depth steadied over time (each frame's depth is its own, so the blur can shimmer on video); following a tracked object (a point, keyed by hand or from a tracker's keys, or a face); a GPU path (about 0.3 to 0.6 s a 1080p frame on four cores).
- **9.**
  - values above 1 (frames are 16-bit, so an EXR's highlights clip as they did through FFmpeg); deep EXR; HTJ2K lossy (OpenJPH has no rate control) and an outside IMF validator run on the HTJ2K package (none here); a pull's mattes are drawn on the source frame at the footage's size, so a mask that depends on effects before it in the chain (none do today) would differ.
- **11.**
  - measuring (a probe needs ArgyllCMS or the calibration software itself; nothing here to measure with); a LUT on the GPU (applied on the CPU to the 8-bit picture as drawn; the HDR viewer's on its picture before its roll-off to the display's headroom; on macOS, whose HDR is relative to the brightness, SDR white is taken as 203 nits); the interface around the picture (menus, scopes) is not corrected; screens told apart by name only (two identical displays on another port swap LUTs); the other generator protocols (a madVR-style or a PGenerator-native one).
- **12. Sky replacement: find the sky, key it with refined edges, put in a still or moving sky that follows the camera, and match the foreground's colour to it**
  - Following the sky through a shot with an object tracker (EdgeTAM) or steadying the matte over time. Each frame's matte is found on its own, so a hard edge can shimmer; Soften helps.
  - A planar or rotation-only solve from distant features when the 3D solve fails on a pure pan (the analysed 2D motion covers pans).
  - A sky library.
  - Sky reflections in water.
- **13. Face reshaping and eye contact: slim or widen the face, jaw, nose, eyes and mouth; turn a presenter's gaze to the lens when they read from a script**
  - Moving the lids with the gaze. Up and down are limited because of this, so someone reading a script well below the lens is only partly corrected.
  - A learned gaze model. Look at Lens redraws the iris and does not re-render the eye.
  - Steadying the mesh over time. Each frame is fitted on its own, so a strong reshape can shimmer slightly on moving footage.
- **14. Parameter expressions and links: drive any keyframable parameter with a short formula (time, frame, wiggle, loops, another clip's parameter, an audio…**
  - Expressions in AAF, OpenTimelineIO or OpenFX interchange: bake first.
  - The Keyframes panel does not cache an expression's curve, and baking a long clip holds the window briefly.
- **15. Lip-synced dubbing: re-render the mouth to match a dub or regenerated words**
  - only the largest face is redrawn; frames are drawn one at a time (no temporal smoothing, so fast speech can flicker slightly); log footage is seen as it is stored; CI does not download the 3.9 GB model, so it runs the model-free part of the test only.

## Phase 8

- **1. Conform check against the offline reference: lay the editor's reference movie against an imported timeline**
  - playing the reference in step in the Source monitor with a wipe or difference view; finding a take by a picture index over the whole project.
- **2.**
  - Regenerate Words aligning its result by itself.
- **3. DCP for festivals and distribution: SMPTE subtitles and closed captions from a caption track, encrypted packages with KDMs for named cinema servers (and…**
  - Interop packages, KDMs with trusted device lists from a cinema's FLM, and 4K 3D (servers do not take it).
- **6. Pulldown and frame-rate conversion for delivery: remove 2:3 pulldown (including cadence broken by old edits), add it on export (23.976p to 29.97i), speed a…**
  - removing other cadences (2:3:3:2, 2:2:2:4, PAL's 2:2 with a field shifted), 25p to 50i and other field-rate conversions, burn-in timecode at the delivered rate (it shows the programme's frames), File › Export Captions at another rate, and loudness measured after a speed change (the programme's is used; a pitch-kept change keeps it). At a break in a removed cadence the frame left with one field is made from it alone.
- **7. Steady depth and focus that follows: depth that does not shimmer on video, for Lens Blur (Depth), Depth Fog, Depth Map, Sky Replacement and Relight; focus…**
  - depth for reframed, 360° and stereo views and nested sequences (they keep the still model's), analysis at more than 30 frames a second (in-between frames are mixed from the two either side), and GPU inference (about 2 s a frame at 518 on four CPU cores, so analysing is a step of its own).
- **10.**
  - the picture in the same MP4 (IAMF beside the video for one upload), Opus and AAC, and demixing parameters (scalable channel layouts, several layers).

## Phase 12

- **2. Surface tracking: a mesh that follows a surface as it bends (cloth, skin, a flag), so paint, a logo, a tattoo fix or a grade's window stays on it**
  - the node graph's effects do not see the clip's surface track.
- **3. Clips as 3D layers: footage, titles, graphics and nested sequences placed and turned in 3D space under one camera, intersecting and lit, and any clip used…**
  - 3D layers are not lit and cast no shadows (put the clip on a 3D Model plane for that); no depth of field; cards are not written into the solve's USD export.
- **4. Shape layers grown into vector graphics: several drawn Bézier paths and primitives in groups, booleans, and the path operators motion designers use…**
  - a polygon, star, line or arrow made into contents keeps its size as it is at the start (a keyed width, height or inner radius is not carried over; the other keys are); path points are edited by drawing a mask, not with handles on the monitor; an SVG group's opacity fades each thing in it on its own rather than the group as one; only the first dash and gap of an SVG dash array; CSS stylesheets and text; gradient stops are not keyframeable; no GPU path (drawn on the CPU like plain shapes).
- **5. VFX shot versions: pulled shots tracked by name, the vendor's renders scanned back in as numbered versions, placed to the frame, checked, stepped up and…**
  - version folders are found by name only (no vendor manifests or shot tracking services); a version whose frames are a different rate than the plate is placed by frame number at the plate's rate; DPX/TIFF versions with no colour tags are assumed in the plate's space.
- **6. Immersive sound as ADM in IMF: the bed and objects with frame-by-frame S-ADM metadata (ST 2067-203, in ST 2127-1's MGA layout) and ADM audio (ST 2067-204),…**
  - frame-wrapped or multi-track ADM files (ST 2131's own example) and gzip-compressed S-ADM are not read; only the first programme is imported, and object size, divergence and zones are dropped
- **7. Captions timed to shot changes: cuts shown on the caption track, snapping, the half-second rules checked and fixed, and EBU-TT-D in and out**
  - shot changes inside a clip need Detect Shot Changes (they are not found as the check runs); whether speech goes on across a cut is known only from word times; EBU-TT-D's optional metadata (originating system, aspect ratio, bar data) is not written.
- **8. Tape and archive sound repair: wow and flutter taken out, azimuth error between channels corrected, and silence stripped from clips**
  - wow in sound with no steady partials (speech alone) is not found; harmonic agreement between partials is not weighed (a weighted median instead); Azimuth is for two channels only (a field's wow is put right on all its channels alike); real archive transfers with known speed errors were not at hand.
- **9.**
  - a profile with the new `kurtosis=`, `response=` or `measured=` keys is not read by builds from before this one (they fall back to 35mm grain); dragging the primaries on the scope itself (they are moved in the Inspector and shown on the scope); the GPU viewer runs these effects on the CPU.
- **10. Keying uneven screens: a clean plate (shot, or made from the footage) for the keyer to correct the screen against, and edges extended so no screen colour…**
  - shadows and bounce light on real screens, and judging keys on real footage by eye; a plate made from the picture needs the screen-colour threshold and shrink set by eye for wide soft edges (the test's 6 px edge needs a 6 px shrink); the Keyer in a compositing graph's key node has no plate track (made-from-the-picture works there); the plate is not cached between frames, so a median over several frames decodes them for every frame; those frames are taken as the clip's source gives them, without the effects before the Keyer; two Keyers with different plate tracks on one clip share the first's.
- **11. ASC Framing Decision Lists: framing decided on set brought in as frame lines and applied to clips, and written out with VFX pulls and conforms**
  - a context's canvases beyond the one matching the media (a derived 'resolve canvas for dimensions') are not chosen between by picture size other than by shape; rotation and flips are reset when a template frames a clip; the FDL viewer's own 'framing chart' is not drawn.
- **12. One export split across render nodes: a long render cut into segments that several computers encode at once, joined into one file**
  - IMF and DCP masters are not split (the farm takes exports, not packages, and their picture is wrapped in one MXF per reel); MXF and MPEG-TS outputs are not joined; segments of a hardware encoder are refused rather than pinned to one kind of node; two-pass bitrate control across the segments; the speed gained on a real network cannot be measured here.
- **13. Reference output over IP as SMPTE ST 2110: uncompressed video (-20), audio (-30) and ancillary data (-40) with SDP, timed from PTP, and registered and…**
  - 4:4:4, RGB and 12-bit video; ST 2110-21 narrow pacing and kernel-bypass sending (AF_XDP, DPDK); ST 2022-7 redundant paths; receivers (IS-04 receivers, IS-05 receiving); IS-04 multicast DNS-SD announcement and IS-10 authorisation; the Node in the app is offered on the output's interface only. Out of reach here: lock to a real PTP grandmaster, pacing on real NICs, and real broadcast receivers, switches and controllers.
- **14. The GPU path completed for playback and export: Y′CbCr frames converted on the GPU, hardware-decoded frames kept in GPU memory, OCIO on the GPU through a…**
  - CI has no hardware decoder to test sharing against. OCIO transforms with dynamic properties (exposure, contrast and gamma set live) on the GPU. Out of reach: speed on real GPUs.

## Phase 13

- **1. OpenFX hosting completed: transition and generator plug-ins, extra inputs for mattes, on-screen controls, and rendering on the GPU**
  - OpenGL renders read back to the CPU between effects (no texture hand-off to the GPU compositor); commercial plug-ins were not at hand to try; V1 controls draw nothing where OpenGL cannot start; a transition plug-in's own controls are not shown on the monitor; a crash on another thread while a plug-in's controls are drawing is still put down to that plug-in.
- **2. Encode quality against the master: PSNR, SSIM, MS-SSIM, ΔICtCp and VMAF (with the new HDR model) frame by frame, worst frames marked, limits in Quality Check**
  - VMAF is built and tested nowhere yet (libvmaf is BSD-2-Clause-Patent, which its authors describe as GPL-compatible, but building it here was refused, so it stays off until S settles it); the sequence's render is subsampled by a box mean, not the encoder's own chroma filter (seen as a small ΔICtCp on flat colours); scoring #3's ladder waits for #3.
- **3. Streaming packages: HLS and DASH over CMAF with a ladder of renditions, audio and caption languages, HDR signalling and SCTE-35 ad breaks from markers**
  - live (sliding-window) packages, encryption (CBCS/CENC) and DRM signalling, low-latency CMAF chunks, AC-3 and E-AC-3 sound, and packaging into MPEG-TS segments; scoring the ladder with Compare Encode is left to the user.
- **4. MIDI learn for any controller: faders, knobs, encoders and pads mapped to any parameter or command, with feedback, soft takeover and automation**
  - MIDI 2.0 / UMP and high-resolution per-note controllers; aftertouch; increment/decrement data entry; learning in dialogs (floating panels work); a hardware button that toggles its own LED state is mapped with Toggle off; mapping a control to several targets at once; per-mapping MIDI output port other than the controller's own.
- **5. A sound-effect sampler played to picture: footsteps, cloth and props on MIDI keys, pads or the computer's keys, recorded in passes onto take lanes**
  - one clip per hit (a pass is one clip); MIDI velocity curves and aftertouch; per-slot outputs or sends (a slot plays through its track); sounds are read whole into memory (no disk streaming for long ones); how real pads feel on each computer's audio latency (Qt reports no device latency beyond its own buffer, which the picture clock already follows).
- **6.**
  - WarpRectilinear2 and the other opcodes (MapTable, MapPolynomial, DeltaPer*, ScalePer*, TrimBounds, FixBadPixelsList on non-Bayer); list 1 and 2 on linear (demosaiced) DNGs
- **7. Camera projection and 3D layers finished: footage projected through a camera onto models and cards, and 3D layers lit, casting shadows and in depth of field**
  - cards do not take models' shadows nor cast onto models; each lit card renders the other shadow-casting cards' pictures again (no sharing within a frame); the USD read-back uses Montage's own USD reader, as tinyusdz is not built in CI; the card's picture is not written into the USD (a plain material); depth of field takes no aperture shape (round only) and is set per card, not on the Camera clip.
- **8. Long-GOP exports that copy untouched pictures: H.264, HEVC and XDCAM HD422 re-encoded only around edits, effects and titles**
  - H.264 copies only from IDR pictures (not from recovery points); open-GOP HEVC entering on a CRA re-encodes its RASL frames with the part before; the VBV state is not carried across a join (each part starts with a full buffer), so a strict HRD check could flag a join; parts spend about 10 % more bits than the same frames in a whole encode; the quality ceiling is a typical rate for the CRF, not measured on the footage (busy footage at the export's own CRF may be encoded); an `hvc1` export whose footage is not found as planned while it is copied is made again, encoded whole; XDCAM's copied leading B-pictures are near, not exact
- **9. Requests for big timelines: tracks pinned to the top, multicam keys for up to 25 angles, and script and MCP calls that run in the background**
  - more than one background job at a time (jobs and plain calls share one queue); jobs do not outlive the server or the app; a script's callbacks run only when it polls, waits or sleeps. A pinned band taller than the timeline does not scroll.
- **10. Masters split across render nodes: IMF and DCP packages, MXF and MPEG-TS joins, hardware encoders, and two-pass rate control across segments**
  - package segments split evenly by frames, not at cuts; the Render Queue panel does not send IMF or DCP packages (MCP and the API do); two passes for SVT-AV1 and hardware encoders, and H.265 in two passes across segments; H.264 in two passes splits into 32 segments at most (one parameter set id each).
- **11. JPEG XL stills, sequences and animations in and out: lossless and lossy, 8 to 32 bits, alpha, and HDR in PQ and HLG**
  - premultiplied alpha is written only with libjxl 0.9 or later (0.7, Ubuntu 24.04's, aborts on it); CMYK JPEG XL is refused, and colour converted from an ICC profile is linear Rec.709 display light, not the profile's own space; camera log spaces are not stated; recompressing JPEGs is MCP-only (no menu item); gallery stills are 8-bit Rec.709; lossy quality is not judged.
- **12. Displacement by another layer, painterly filters, and the hard mix blend mode**
  - displacement and the painterly looks run on the CPU only (the GPU compositor falls back for a clip with Displace by Layer; Painterly is a per-clip effect, done on the CPU like the other filters); a bin item as the map (a track or the clip itself only); during a transition the map track is hidden only for the clip under the playhead's cut (as for Track Matte and Sky Replacement); whether the looks please is not tested.
- **13.**
  - real decks and real DAWs or edit controllers (their timing shows only on the bench); MTC and MMC (their specification needs an account); split audio edits and audio In/Out points; the deck's picture delay for feeds without their own timecode is set by hand (latency in frames); Windows runs the protocol tests but not the cable ones (no pseudo-terminals).
- **14. Capture over IP: SMPTE ST 2110 receivers for video, audio and ancillary data, connected through NMOS, with ST 2022-7 redundancy, and 4:4:4 and 12-bit both ways**
  - the Source monitor does not show a live input (record, then cut in the growing file); NMOS senders still offer one leg (the second path is sent, but controllers see only the first); receivers take one video, one audio and one data stream (no -22 compressed video, no -31 AES3, no -41); real facility networks and PTP grandmasters only on the bench.
- **15. IMF with ProRes pictures: SMPTE RDD 45 (Application ProRes) packages, with ProRes in MXF as RDD 44 maps it, written and read**
  - the spectrum is of the whole programme as heard, not of the signal at the EQ's own place in the chain; dynamic EQ, matching to a reference and loudness matching between settings are left out on purpose. Fixed 6 Nov: a dot clicked without moving, the wheel and the arrows write only what they change (no keys on a keyframed band's other settings, no undo step for a click); the display draws at the sequence's sample rate; each band keeps its own filter state by its slot as bands come and go, a band switched on or added starts from rest and fades in over 10 ms, one switched off fades out, and Solo crosses over in 10 ms with the bands kept running; filters zero state below -400 dB after each block and effect chains run with flush-to-zero/denormals-are-zero (x86 SSE, ARM64, and since 7 Nov 32-bit ARM with an FPU and MSVC on ARM through `_controlfp_s`: `fx::DenormalsOff`); MCP refuses band settings out of range (type, slope, on, hz, db, q), slopes other than 12/24/36/48 and more than 16 bands with low and high; shelf and tilt Q are capped at 2; the band settings' names are listed for translators as patterns ("Band %1 (Hz)", which `language::engine` fills in) and the Keyframes panel names them. Fixed 7 Nov: a band removed as it plays fades out where it was (as one switched off), the filter sections a band stops using (a shallower cut, a tilt made a bell) are cleared and all are flushed, Solo moved to another band while held crosses over, and `ParametricEq::set` allocates nothing once set (it runs every block while a band is keyframed). Fixed 8 Nov: up to three filters Solo left fade out at once, so moving it on before the last move's fade is done lets none go in one sample; the mixer's call allocates nothing either once an effect has played (its parameter values and the EQ's bands kept in vectors that keep their room).

## Phase 14

- **1. Plug-ins kept out of the program's way: audio (VST3, CLAP, LV2, AU) and OpenFX plug-ins run in host processes of their own, so a crash or a hang bypasses…**
  - in a host shared by several plug-ins (vendor or shared grouping) a crash while loading cannot be put down to one of them, so nothing is blocked. MIDI and instrument plug-ins are not hosted by the editor at all. The macOS and Windows paths (semaphores and events, `posix_spawn` with the bundle, job objects, the editor in its own window) are written to compile and were not run here
- **2. Every common effect on the GPU: blurs, keys, track mattes, adjustment layers, transitions, warps, the colour tools and OpenFX textures, so playback stays on…**
  - the Keyer's clean plate made from the picture itself (it reads the picture as the key sees it and other frames of the clip, which the CPU does not have on the GPU's path); OCIO dynamic properties (Montage's OCIO effect has no exposure, contrast or gamma of its own to set live); the "no read-back" test was therefore not written. Smooth Cut and OpenFX transitions mix on the CPU, and an adjustment layer inside one sends the frame there. Speed was not measured on real GPUs: a box pass costs 2r+1 reads a pixel (the CPU's sliding window does not grow with the radius), and a transition or matte takes two or three full-canvas passes more than a cross dissolve does. Near black in PQ a strong Crosstalk that pulls a channel to almost no light magnifies the compositor's own rounding (millionths of a code value) about three hundred times, past 1/1023, as it would any change of its input; the test's PQ setting is one that does not.
- **3. Track groups and group comping: tracks edited, mixed and comped together, takes identified across tracks, and colour labels on tracks carried in interchange**
  - OTIO is the only format that carries them. There is no `montage_comp` tool: comping is `montage_takes`' comp action, which acts on groups. A punch-in recording (not a loop), MCP's `record` and the VoiceoverRecorder's single take go to one track. Groups hold whole tracks, not folders; a group's switches cannot differ by track. A grouped volume move held under the top of every fader may move the others by less than the one moved when one of them is near +12 dB. Translations of the new texts are left for drafting.
- **4. Long-GOP exports that broadcast ingest accepts: the hypothetical reference decoder kept across every join, recovery-point entry, AV1 copying, and an HRD…**
  - each broadcaster's own ingest checks beyond the standards' models. The checker takes the first schedule (SchedSelIdx 0) only, checks by access unit where HEVC states sub-picture parameters, and with low_delay_hrd_flag set takes a picture that arrives late as allowed (C.4's big pictures) without moving the removals after it. MPEG-2's VBV was written without the standard's text. AV1 has no buffer model checked (its decoder model is optional and rare) and VP9 is not copied. MPEG-2 at a variable rate and footage whose copies state no vbv_delay are joined without a buffer model. The Export dialog has no setting for a stated HRD (smart rendering keeps the footage's; MCP and the command line state one). A copy declined at a join for its buffer is encoded, which costs time but not quality. Translations of the new texts are left for drafting.
- **5.**
  - libjuice cannot be kept from sending from this computer's own address, so with relay only Montage may reach a browser's address at the relay directly (everything still passes the relay). TURN's time-limited REST credentials are not made; the relay's password is kept in Montage's settings as the passphrase is. Sizes are steered by loss alone (no delay-based estimate or probing), so a link that is slow without losing packets is not noticed; one encoder per size costs CPU for every size someone watches. The HDR pixels are read with `VideoFrame.copyTo` (a canvas would be 8-bit). Guessers spread over many networks still share the newcomers' pool until each has guessed wrong once. Translations of the new texts are left for drafting.
- **6. Streaming and broadcast sound completed: live (sliding-window) and low-latency packages from Capture's inputs, MPEG-TS segments, and AC-3 and E-AC-3 sound…**
  - DRM (left out, as planned). E-AC-3 stops at 7.1 (no height channels or objects), and AC-3's Lt/Rt preference is stated, not matrix-encoded into the stream. Live packages carry one sound stream and no captions, chapters or ad cues, and have no LL-HLS rendition reports or playlist delta updates
- **7. IMF for broadcasters: Application DPP (ProRes, SMPTE RDD 59-1), and Application ProRes completed with interlaced, 4:4:4, alpha and full-range pictures**
  - Application DPP's 4:4:4 (4444 and 4444 XQ, 12 bits) and Application ProRes 12-bit 4444 are read and checked but not written, as FFmpeg's prores_ks encodes 10 bits only; packages with alpha are not written either, as RDD 45 5.2.1 allows no encoded alpha (the encoder, track file writer, reader and decoder handle it, for track files outside IMF). RDD 59-1 was built from its July 2021 public committee draft (SMPTE's library refused the download here), so any change in the published edition is not in it
- **8. Focus checks: focus peaking on both monitors, and soft shots found by Quality Check and in dailies**
  - focus judged against intent (a deliberately soft shot, or a rack focus, is reported, to be dismissed), as planned. Comparing angles uses typical sharpness, which differs with what a shot shows (a wide on foliage against a close-up on a face), hence the generous half. Heavy grain (σ about 10 code values) hides motion blur, and a smear under about 5 px reads as neither; a moving subject over a still background is judged by the busiest tiles, which may be the background. Dailies are read frame by frame at up to 960 px (long takes take a while), and Quality Check renders the picture a second time for focus (the other picture checks' 160 px pass is kept as it is, so what they are judged on does not change); the remote-grading link does not carry peaking. Translations of the new texts are left for drafting.
- **9. Speed where Montage is slow: tape repair by FFT with progress, cancellable raw development, a threaded DCP colour conversion, one chroma filter at every…**
  - tape repair keeps the exact DFTs rather than a phase vocoder's estimates (those would change the result, which is kept the same as before within 1e-6), and the old code is kept beside the new for the comparison. Analyses and transcodes started from the app's dialogs still run in their own dialogs, not in the job store (MCP's are: they resume); an MCP call's resume runs it again from the start, as the render queue does, and a call that changes a project is listed but only resumed when asked. The speed-ups were measured on this machine's four cores while other work ran; users' machines were not tried. Translations of the new texts are left for drafting.
- **10. Motion graphics remainders: text on a mask's path, per-character extrusion, motion blur on animated letters, and shape paths edited on the monitor with…**
  - a title follows the masks of its own clip only (not another clip's), and a mask's feather and expansion do not change its path. An SVG's text titles take its place and size, not the layer's rotation or scale, and are placed once (they do not follow the layer when it is moved later, and importing again into the same layer adds them again); text paths (`<textPath>`), per-glyph positions and rotations, and other transforms of its text are not read. A 3D title's animations set depth only (they do not move, turn or recolour letters in 3D). Motion blur renders the whole title once a sample (a long shutter on a long title takes that many times as long). The keyframe panel shows a shape path's coordinates one by one, not as one row as a mask's. Translations of the new texts are left for drafting.
- **11. KDMs for every screen of a release: cinemas and screens read from Extended FLMs (SMPTE ST 430-16), one KDM per screen with its projector as authorised…**
  - FLM-x exchange with TDL operators (it needs their accounts), and FLMs from real cinemas and their servers (none to hand; the schema's own example cannot be used, as one of its certificates is cut short). An Extended FLM's facility-level devices (a TMS) and capabilities other than the KDM mail addresses are not kept; nothing is mailed. An ST 430-7 FLM with several security managers leaves its other devices out of KDMs (they can be added to a screen by hand). Chains are checked for their signatures and ST 430-2's names and keys, not for revocation or each certificate's dates (a booking checks the server's). Translations of the new texts are left for drafting.
- **12. AV2 in and out: decoding through dav2d and encoding through AVM, in IVF, OBU streams and MP4 as AV2's draft binding has it**
  - av2-tools' demuxer does not read the MP4s back (its build fetches unpinned dependencies, so it is not built). Writing is 4:2:0 at 8 or 10 bits only, in showing order (no reordered MP4 with `ctts`); the `av2E` entry is read, not written; MP4 holds AAC only, and chapters, timecode and container metadata are not written; HDR10+ stays a JSON file beside it. dav2d's stale sequence header parser and its skipped metadata groups are worked around in Montage. Opening a file indexes every temporal unit (and decodes the stream once when its output is not monotonic), each time a decoder opens it. Packages are built without AV2 until its licences are cleared. Translations of the new texts are left for drafting.
- **13. Audio devices for professionals: JACK and PipeWire, ALSA, Core Audio, WASAPI exclusive and ASIO, with the device's own latency reported and compensated in…**
  - ASIO (the host is there, but no build has the SDK, which cannot be fetched under its licence). Clock sources are listed and chosen only where a host offers them (JACK's is its server's; PortAudio offers none); PortAudio gives no notice of a device's rate change. Scrubbing, the sound library's preview, remote review and timecode chase still play through Qt Multimedia; the sampler panel's pass is tested through the playback clock it follows, not end to end. The JACK test did not run here (this container has a JACK library but no server), nor did ALSA build (no ALSA headers); a CI step would take `sudo apt-get install -y --no-install-recommends libasound2-dev jackd2`.
- **14.**
  - the Vulkan path waits for the decoder on the host rather than in the compositor's submission, and decoders on a shared device wait while each composited frame is submitted and finished (the RHI submits and waits in one call). A multiplane frame is copied on the GPU again at each draw, and a VA-API frame imported again (not kept with the cached frame); a frame the CPU copied back keeps that copy too, beyond what the frame cache counts. A device really lost while shared with FFmpeg is set up again once on the same device; lost again, frames render on the CPU. Exports read each composited frame back once, as before.
- **15. Live inputs completed: any Capture source live on the Source monitor and in a multiviewer, ST 2110-31 and -41, NMOS senders offering both legs, and several…**
  - ST 2110-22 (JPEG XS) is out, as flagged. The AM824 label layout (block start, frame start, parity, C, U and V above the 24 data bits) was worked from IEC 61883-6 and IEC 60958 as published summaries describe them, and the -41 data item header and SDP parameters from public descriptions: SMPTE's texts of ST 2110-31 and -41 were not read, so another maker's -41 receiver may disagree. Fast metadata is not kept in recordings, and the Reference Output and `montage-cli st2110` do not send -31 or -41. Choosing an input to record while it is watched opens its feed again (an SRT caller must call again). The live picture is SDR, at most 1280 by 720 on the Source monitor and 640 by 360 in a tile; tally is not sent to cameras. Real PTP grandmasters, facility networks and other makers' ST 2110 and NMOS gear only on the bench; multicast DNS-SD on macOS may be refused by Local Network privacy.

## Phase 15

- **3. Encode quality by VMAF on every build, and ladders that spend bits where each shot needs them: libvmaf built everywhere, HDR VMAF where libvmaf has it, the…**
  - HDR VMAF, as libvmaf v3.2.1 has no HDR model (the code takes one from the models folder, or built in once a release has it; nothing tests a real HDR model). Shots come from cuts and shot-change markers only: generator-to-generator edits are not cuts to `captionShotChanges`, and scene detection is not run by the packager. Budget mode spends each rung's rate over the range; it does not move bits between rungs. Per-shot rates on MPEG-TS segments and in live packages were not tried. The trials decode the render again for each rung and each refining round, and a round encodes every shot again, settled ones too: correct, but slower than it need be on a long programme. The quality the ladder delivers was not checked against viewers' opinions.
- **5. Live streams with what a channel carries: several sound languages, captions, ad cues and chapters in live packages, and LL-HLS rendition reports and…**
  - chapters do not come from markers (a recording being made has none; markers on the Source monitor's growing clip are not read back). The recording keeps only the main sound. 708 captions are read as 608 is, by `captionsFromCc` (service 1's pop-on captions), and only one caption language is offered. A cancelled break whose event message was already sent stays sent to DASH players. Every playlist is rewritten after every part (many renditions mean many small writes), and the captions are decoded again over 30 s at each segment's end. A track that starts a segment after the pictures is left out rather than added. No test of AC-3 sound with several languages (the packaged FFmpeg has no AC-3 encoder).
- **7. IMF to its 2026 editions, with event metadata: Application #2E to ST 2067-21:2026, markers carried as ST 2067-206 event-based text metadata, and Application…**
  - other tools' events tracks in an earlier package are not carried into a supplemental (as with other sequence kinds Montage does not make). Markers are not offered in #5, ProRes or DPP masters. Byte for byte, 2021-edition packages were checked against the 2026 edition's without markers and by reading the change, not against a build from before it. RDD 59-1's COLOR.5 (Rec.2020 SDR) and stereoscopic DPP are not offered, as Montage has neither for IMF.
- **8. Titles in 3D, completed: letters moved, turned and coloured in 3D by animators, titles on another clip's masks with feather and expansion, SVG text on paths…**
  - letters do not cast shadows on each other (item 9's one shadow pass is to give extruded titles shadows); 3D titles have no letter motion blur. SVG `textLength`/`lengthAdjust`, `method="stretch"`, `side="right"`, vertical text, `baseline-shift`/`dominant-baseline` and per-tspan styling are not read (a text keeps its own element's style). The blur split still lays out the title at every sample (only drawing is saved).
- **9. 3D compositing completed: shadows between cards and models both ways from one shadow pass, cards' pictures written into USD exports, tinyusdz built and…**
  - 3D titles (render/Title3D draws its own letters) neither cast nor take these shadows. A card's picture in USD is its first frame's only (no picture sequence). Used flat, a card or model with the camera's Focus Distance 0 focuses on its own middle, not the scene's. Outside a sequence frame's render (a single clip's preview) a model takes no card's shadow, and inside it a card's shadow comes from its plain picture, not one a transition has finished. MCP `montage_add_camera` does not take the lens settings yet.
- **10. Sound through the professional device layer everywhere, with the sampler and MIDI learn completed: scrubbing, previews, remote review and chase on JACK and…**
  - clock sources are not offered (PortAudio does not expose Core Audio's, and JACK's backend lists none to a client). A slot's output applies to recorded passes only: playing live, every slot is heard on the sampler's track. The JACK rate test needs libjackserver with the dummy driver; it ran here and is skipped where they are missing. Drawn velocity curves are set over MCP only (the panel shows and keeps them). A grouped take on an input with fewer channels than tracks gives the tracks past them a copy of its channels.
- **11. Editing touches: an In–Out range nested in place across tracks, several timeline clips pointed at one bin item at once, the last edit points selected again,…**
  - a transition across In or Out is not carried (the cut there becomes a hard cut, and a dissolve just inside loses the frames before In); a range ending in an empty stretch makes a compound that ends at its last clip (the rest stays a gap); a locked track inside the range stays where it is, so a picture on it now sits above the compound's lower layers. The outer tracks' settings (volume, pan, inserts) are not moved into the nested sequence: a range whose sound tracks have different settings is mixed by the compound's track. Reversed and speed-changed clips are stamped with the source time at their first frame. Stamping copies the rendered WAV once more. No MCP tool for Extract Sound to Files.
- **12. Montage's own leftovers: every HRD schedule and AV1's decoder model checked, VP9 GOPs copied, MPEG-2 at variable rates joined, a stated HRD in the Export…**
  - Dialogs with a progress dialog of their own (ADR, auto-duck and auto-mix, the captions panel's three, the conform check, the Inspector's, lens calibration, pull shots, scene detection, the DCP and IMF makers) are not in the job store, and only the Project Manager's job is taken up again: an analysis cut short is marked failed, since its result lived in the dialog. The consolidation starts again from its beginning (files already whole are written again), and the test stands in for the kill by stopping it through its dialog and rewriting the record as a gone process's. Two Montages started in the same instant can still both take one job up (the render queue's window, narrowed here). The Export dialog's row is for x264 and x265 only (MPEG-2's and AV1's rate controls are not stated from it). AV1's decoder model is run at the level's rate with a second's buffer as Annex E has it; operating points with their own layers are told apart by their OBUs' layer ids, checked here on single-layer streams only. Rounded times are read for AV1 and VP9 in Matroska and WebM only (H.264 and HEVC footage there at such rates is still encoded), and only where the first picture sits within a millisecond of the file's start; VP9's superframes are taken as libvpx writes them. A variable-rate MPEG-2 join takes its mode from the first GOP copied: constant- and variable-rate footage mixed in one export has the other kind encoded. OpenFX plug-in failures still stop any export running (they are not per thread). A network's first try is always free, so guessing from very many networks still gets one try each before rationing; the fewer-tries rule for many networks is reasoned, not tested (the test has 73 networks). The macOS capture tag's cause was not found here (no macOS run): the recorder and decoder changes are what could be reasoned, and the test now fails there if they were not it. ICC profiles for video are read and written in MOV and MP4 only (Matroska and MXF carry none); an AVIF whose layout the post-processing does not know keeps code points alone, and a gain-map AVIF's base picture gets no profile. The chroma migration treats any project without the two markers as old (development builds between 31 October and 10 November count as old too), leaves offline media unmarked, and opens each video once when such a project is loaded. A shot-change marker goes on the picture's clip only, not its linked sound. The new texts are listed for translators but not drafted. A test_app run that is killed with unsaved changes leaves a recovery session in the user's data folder, and every test_app after it waits at Recover Unsaved Work in its set-up: the suite has settings and a job store of its own but no recovery folder (`MONTAGE_RECOVERY_DIR`, set by hand for the run counted here). The suite's set-up was left as it is.
- **13. HDR on Linux: the monitors' surfaces described to the Wayland compositor as PQ or HLG with the sequence's mastering light, through Wayland's colour…**
  - nothing of the Linux HDR path is built here (this computer's Qt is 6.4, without the RHI, and has no Wayland development files): it is compiled and run only in CI, under Weston on a software renderer (here it was syntax-checked against stand-in headers). Real HDR displays, and KWin's and Mutter's handling of the description (tone mapping, reference white), are not checked; nor is Qt's own path (6.10.2 or later without Montage's binding), which CI does not compile. A desk with SDR and HDR displays side by side is reasoned from the protocol and from compositors' sources, not run (Weston headless has one output): which answer stands when; the two seconds stand in for the surface entering an output, which is not listened for; a viewer that stopped on an SDR display starts again only when Qt says its window is on another screen, which for a window lying across two outputs need not be when the viewer itself is back on the HDR one; before the surface exists a window spanning two outputs gets the compositor's choice. A compositor that dies: Montage's own calls fail into SDR with the reason, but Qt ends the application when its Wayland connection breaks (unless `QT_WAYLAND_RECONNECT` is set); not run. Why Weston's in-shader blending is black under llvmpipe was not found (Weston's or Mesa's fault; not reported to either), so CI checks Weston's other blending path only. Mastering primaries are always P3-D65. HLG is described only where the compositor lists it; Weston's output in CI is PQ only. The last pass's GLSL is written at run time for OpenGL only (not baked for other graphics APIs, which Linux's viewer does not use). Small things left from review: the surface is hidden through two hooks where one would do, and the shader bindings are listed twice.
- **15. JPEG XS in and out, and ST 2110-22: SVT-JPEG-XS decoding and encoding, JPEG XS in MXF and over RTP, -22 senders and receivers with NMOS, and -41 to its 2026…**
  - other makers' -22 and -41 senders and receivers, real network interfaces at full rate and PTP lock are not checked; everything here is Montage to Montage over loopback, with SVT's tools and AMWA's suites as the outside references. `scripts/nmos-check.sh` runs in CI only (its JPEG XS and AES3 run was not run here). SMPTE's ST 2110-22, ST 2110-41 and ST 2124 texts were not opened in this session: what is written follows RFC 9134, AMWA BCP-006-01 and bmx's ST 2124 writer, and the -41 changes are as the item's earlier commits made them. A JPEG XS feed is decoded on the thread that receives its packets (a decode slower than a frame loses packets rather than whole frames), and recorded as JPEG XS it is decoded and coded again, not passed through. Interlaced JPEG XS is refused. A file ended mid-feed keeps the sound that had come ahead of its last picture (up to a moment more than its pictures; the same sound begins the next file). A feed first watched keeps a watched tile's four decoding threads when it is then recorded. A live PQ feed's peak is taken as 1000 nits (nothing in the SDP says); live HDR is shown through `hdrViewImage` only, and the HDR surface part of `liveHdrOnTheSourceMonitor` is not built here (Qt 6.4). Montage's NMOS receivers do not advertise audio/AM824, and `recordTo` with `wait` runs on the GUI thread in the multiviewer (a moment, while the feed's thread reaches its next picture). The Export dialog offers the JPEG XS presets in builds without bmx, where only raw files can be written.
  - the secret (like the relay's password) stays in plain text in Montage's settings, as Montage has no keychain to keep it in; a slow name server has no test (none here to stand in for one); the guess rate's minor point is with partial #22.

## Phase 16

- **1. Per-shot ladders that mean one thing on every rung: VMAF scored at the size the viewer sees, the rung's cap held in the delivered stream, a quality floor…**
  - the encoders' own per-shot rate limits (x264's zones with their VBV, SVT-AV1's maximum rate) are not passed to the delivered encode; the cap is held by measuring each delivered shot and encoding it again, coarser. HDR VMAF still waits for a libvmaf release with an HDR model. Viewers' opinions were not asked. The equal-VMAF comparison is made for grain (item 6); per-shot against fixed ladders is still compared at the fixed ladder's rates, since rungs take a rate and not a CRF. The dialogs' new texts are not yet in the .ts files.
- **3. Every long task a background job: ADR, auto-duck and auto-mix, the captions panel's three, the conform check, lens calibration, pull shots, scene detection…**
  - the Inspector's analyses that are a single call keep no finished parts, so one taken up starts again from its beginning. A DCP's or IMF master's check stopped by hand after the package was made reads as cancelled rather than made with its check stopped. The new texts are not yet in the .ts files.
- **4. The last effects on the GPU, within a memory budget: people masks, Refine Edges and model depth, the Keyer's own clean plate, the composite graph's nodes,…**
  - the composite graph's nodes as GPU passes; Refine Edges on a grade node's key; Displace by Layer in a transition; shape groups past eight deep; Smooth Cut's flow in pyramid passes; wide glares split into smaller kernels; tiles for frames over the budget (such a frame is drawn on the CPU instead, so Lens Blur (Depth) at 7680 by 4320 under 1 GB is not kept on the GPU); read-backs asked ahead and collected after the frame
- **5. Editing and effect touches from the week's releases: Bevel Alpha and Bevel & Emboss, a take's waveform drawn while it records, ducking that follows the…**
  - the bevels have no GPU form: the GPU compositor makes such a layer on the CPU (they are among the effects `gpuEveryEffect` lists), so the roadmap's GPU-against-CPU check of Bevel Alpha is not made.
- **6. Grain carried beside the picture in AV1: a shot's grain measured, taken out before the encode and written as AV1 film grain parameters for each shot, so the…**
  - the roadmap's bounds hold for the test's grain but not in general: coarse grain's size comes out up to 1.7 px small (2.99 for 4.65), a 10-bit negative-like response (1.0) up to 38 % off in strength, and colour correlation is overstated (0.85 for 0.70), since AV1's model has one autoregressive filter per plane and chroma from luma; each is a limit of the model as fitted, and tightening them was not tried. Streaming rungs do not carry grain yet, and per-shot ladders do not score against the cleaned master. The Program monitor has no decoder preview (the synthesis is there, `av1ApplyFilmGrain`, but not wired to the viewer). There is no library of saved profiles to name: `film_grain` takes a profile's text. Content Credentials and frame rate changes are refused with grain carried (the headers are written after the file is made). The buffer check of an export with `hrdCheck` runs on the cleaned file before the parameters are added (a few hundred bytes). `scripts/build-svt-av1.sh` and the SVT-AV1 test run in CI only.
- **7. 3D titles in the scene: letters that cast and take shadows with cards and models, letter motion blur in 3D, a colour or a picture for each face, cards'…**
  - letters casting and taking shadows with cards and models (Title3D is a generator with its own rasteriser and camera and does not stand in the 3D layers' scene, so joining `ModelShadowWorld` means putting it there first); letter motion blur in 3D; extruded titles written to USD as meshes; Focus Distance 0 on a flat card focusing on the scene's median depth (it still focuses on the card's own middle); `method="stretch"` and vertical SVG text, which are set as plain text with a note from the import. The USD sequence is read back by Montage's reader only (CI's tinyusdz helper reads one picture). A track picture on a face is taken in the working space and goes through the titles' SDR-to-HDR mapping with the rest of the title.
- **8. Splats cleaned, thinned, drawn on the GPU and read from glTF: stray splats picked out by opacity, size and distance to their neighbours or by hand, a draft…**
  - splats drawn on the GPU (a compute radix sort and RHI passes): they are still drawn on the CPU. Khronos's sample files were not checked.
- **9. Live feeds in over WebRTC, and what a channel carries completed: Capture as a WHIP endpoint for a browser, a phone or OBS, every caption service and sound…**
  - every 708 service and 608 channel as a caption language with roll-up shown as it builds, every sound stream kept with its language, chapters from markers, playlists rewritten in one pass, a late track joining at the next segment, and a cancelled break ending its DASH event, for lack of time. This machine's FFmpeg 6.1 has no `whip` muxer, so no Package job sends through it; hardware encoders and phones were not tried.
- **10. Browser review through any relay: TURN over TCP, over TLS and over IPv6, the relay's answers checked, a link that ends when it says, and a right passphrase…**
  - the coturn rows (TCP only, TLS only with a certificate made by `openssl` in the test, and on ::1) run only in Linux CI with `MONTAGE_TEST_TURNSERVER`
- **11. Delivery finished: IMF events in every application and as JSON, Application DPP's sound and timed-text rules checked, ProRes held to its target sizes and…**
  - no 12-bit ProRes file from another maker's encoder was at hand, so copying untouched frames is tested on Montage's and FFmpeg's own 4444. A CRA picture's use of the alternative delays is set by external means and is not modelled. The new texts (the ProRes depth, "Translated into %1") are not yet in the .ts files.
- **13. HDR on Linux, second part: Qt's own colour management compiled and run, a window moved between an SDR and an HDR output, HLG, the sequence's own mastering…**
  - Weston with two outputs and the enter event read from its protocol log (Weston 16's headless backend gives one head; two outputs would need its nested backend in an outer Weston, and its kiosk shell gives a client no way to move a window between outputs); HLG; the live PQ or HLG feed on the HDR surface; Montage staying up in SDR when Weston is killed with Qt's reconnection on; the black in-shader blending traced. Only CI compiles `MONTAGE_HDR_VIEWER` and runs the Qt 6.12 job.

## Phase 17

- **2. Titles in the 3D scene, second part: letters that cast and take shadows with cards and models, letter motion blur in 3D, extruded titles written to USD as…**
  - a title in the USD stands as at its clip's first frame (no motion), a mirrored transform is not handled, and its sides are exact only at the faces' depth through another lens or a transform. In the scene a face filled with a track's picture shows that picture's colour at the mesh's corners only, and the title is lit by its light read as a 3D layer's light is, so the same settings light it differently in and out of the scene. Titles seen through a file's camera do not join the scene.
- **4. Motion blur that follows the edit: a clip's keyed transform blurred through a shutter, Motion Blur on footage measured over the sequence's shutter so speed…**
  - an adjustment layer's moving transform on the GPU (it is drawn on the CPU). The Sequence Settings dialog's new texts are not yet in the .ts files.
- **6. Keyframe, monitor and folder touches from the week's releases: a selection of keys stretched in time, more easing curves, pinch and swipe on the monitors…**
  - Montage has no preferences window, so the program for Edit in Another Application is asked for the first time and changed from the same menu. A layered file is read as Montage reads any still. Easings in the other interchange formats (OTIO, AAF, EDL) are baked or linear as before. `montage-cli encode-folder` has no automated test of its own.
- **7. What a live channel carries, completed: every 708 service and 608 channel as a caption language with roll-up and paint-on shown as they build, every sound…**
  - a marker moved or renamed while recording becomes another chapter (the one it was stays: a live package's chapters are not taken back). Captions are checked by reading them back, not by a player drawing roll-up rows.
- **8. The last effects on the GPU: the 13 with no GPU form, the composite graph's nodes as passes, frames over the budget drawn in tiles, read-backs asked ahead,…**
  - Patch Fill, Paint, Film Negative and Faded Colour Restore are still the CPU's (the last two run on the source frame before the input transform, with the shot's levels measured over its frames, where the GPU's chain does not reach yet), and so are the masked forms of ACES Gamut Compress and the OpenColorIO Transform. The composite graph's nodes as passes, frames over the budget drawn in tiles and read-backs asked ahead were not reached.
- **9. JPEG XS and ST 2110 completed: feeds recorded as they arrive, decoding on a thread of its own with whole frames dropped when late, multiviewer tiles decoded…**
  - the four JPEG XS parts build only with `MONTAGE_WITH_JPEGXS`, so what only running shows (SVT-JPEG-XS's behaviour, the decode thread's timing, bmx's descriptors) is seen first in CI. The picture header's byte offsets used to read Fq (and Cpih and Nly), and the interlace bits of the video support box's frat (bits 31 and 30 set to 1: interlaced, top field first), are taken from memory and not checked against the standard's text. A lossless file's decoder is made again for each picture. The Export dialog has no lossless choice (settings and MCP only), and MCP's `jpeg_xs_lossless` and `jpeg_xs_alpha` have no test of their own. The feed's HDR metadata goes with the pictures to the recording's encoder, but whether the recorded file states it was not checked.
- **11. Montage's own leftovers: OpenEXR moved past its new security fixes, Qt 6.12.1 in CI, checked downloads, colour and stills leftovers, plug-in, job and…**
  - ICC profiles in MXF (FFmpeg's MXF writer has no place for one); the Halftone cell edge (in the GPU shaders, #8's area this phase); tape repair's speed; Inspector analyses other than Stabilize keeping finished frames (tracking a mask is already per frame; the others are short); the test of the 512-connection eviction (the live packager, #7's area this phase); a second card in the migrations. SVT-AV1 v4.3.1 is built under #3.
- **12. Translations caught up: every text added since the drafts in the .ts files, machine drafts for them in the seven languages, the engine's texts listed, and…**
  - machine drafts. No translation model is installed where this ran (`montage-cli draft-interface` says so), so the new texts have none; `montage-cli draft-interface translations/montage_<language>.ts` makes them where the models are. The new dialogs were not looked at in Arabic at 1280 by 800.
- **13. HDR on Linux, third part: HLG described, the live HDR picture on the HDR surface, two outputs under a nested Weston, Montage staying up when the compositor…**
  - the viewer saying which transfer it uses (the monitor panel was another item's file this phase); the multiviewer's focused tile on the HDR surface. Under the Wayland backend the PQ output rests on its colour profile alone (that backend gives outputs no PQ EOTF). With Qt describing the surface (Qt 6.10.2 or later), the compositor-gone and two-output checks assert less, as what Qt says on the new display is not known. The black blending was not traced past what Phase 16 found (`GL_EXT_shader_framebuffer_fetch_non_coherent` under llvmpipe), and Weston's dropped transformation was not reported to Weston. Only CI compiles `MONTAGE_HDR_VIEWER` and runs Weston.

## Phase 18

- **1. Consolidate for finishing: image sequences and movies, each shot in its own format or one chosen, handles in frames or timecode, names from a pattern,…**
  - Bit depth is not a choice: each image format has one depth.
  - Sound is trimmed as interleaved WAV only, not as one file per channel.
  - MPEG-2 trimmed in its own format is transcoded to ProRes rather than cut a GOP at a time.
  - FFV1 trimmed in its own format is coded again as FFV1, not stream-copied: the smart renderer copies ProRes and DNxHR only.
  - "Hidden" counts only footage that fills the frame untouched; a covering title or a scaled clip does not count.
- **2. A Preferences window: every setting Montage keeps in one searchable place, with defaults restored, settings saved to a file and read from a facility's, the…**
  - the new texts (about 150) are in the seven .ts files unfinished, for drafting with the others. Settings that are a dialog's own last choice (the Export dialog's options, Monitoring's devices, the keyboard map) stay where they are and are listed as remembered choices rather than settings. The registry covers the keys the code reads through the settings store; switches that are only environment variables for testing (MONTAGE_NO_PLUGIN_SCAN and others of that kind) are not settings and are left out.
- **3. AAF for the sound handover, completed: pan and its keys, gain keys with their curves, track volume and pan automation, speed ramps as varying speed, and the…**
  - AAF's Bezier and cubic interpolators are not written (their tangents live in extension properties other programs read differently), so curves go as points; a held step in a track's automation is sampled every frame, so it becomes a one-frame ramp. Pans of stereo clips and tracks are not carried (AAF's pan is mono), and warned about. The pyaaf2 checks run in CI only.
- **5. Grain on every rung, second attempt: streaming packages carrying AV1 grain as parameters, trials scored against the cleaned master, the grain seen on the…**
  - Bounds held looser than the roadmap's "within Phase 16's bounds" (Phase 16: strength to 1 dB, size to 10 %). At 540 lines the darkest stop reads 21 % and 27 % strong (Phase 17's full-size test reads 19 %): not the coding, which the measurement leaves out, nor the spacing of the scaling function's points (denser points near black tried; no better, and worse for Phase 17's test). The stronger shot's grain comes out 27 % finer than its own at that size (1.96 px for 2.70) while the weaker shot's is within 2 %. The fit is not the cause: the lag-3 coefficients' own grain, drawn without the decoder's blocks, is 2.70 px. AV1's decoder builds the grain in 32-sample blocks cut from one 64-sample template at random offsets, so what is coarser than a block repeats from block to block: drawn that way on a flat grey it is 2.19 px, and 1.96 on the test's ramp. Coefficients fitted to grain 1.1 to 1.6 times coarser, judged by the grain a decoder draws (the decoder's synthesis measured in 64-pixel windows), were further from the profile at every one of them, so the fit is kept and the size bound stays at 35 %, with the reason in the test (b06328a). Phase 17's own size check passed only because it measured the coding's noise with the grain.
  - Equal VMAF: on the test clip the rungs' rates cap both packages short of VMAF 90 (carried 54 to 60, coded 38 to 54), so the saving is measured at a VMAF no lower rather than an equal one, and the package coding the grain is scored against its own grainy render, not against the cleaned one.
  - ladder.csv gives the parameters' cost per shot (`grain_kbps`), not the saving against coding the grain, which would need a second package.
  - Grain as Decoded is always 8-bit 4:2:0 limited at the sequence's size: not a chosen rung's size, depth or range. It is in the Playback menu, not a View menu of the Program monitor's own (it has none).
  - Save Grain Profile… is in the Clip menu beside Measure Grain as Preset; Montage has no Measure Grain dialog to put a button on.
  - Each shot's rate limit given to the encoders: built (x264's and x265's VBV over the shot, the rendition's level kept; SVT-AV1's maximum rate over each segment) and taken out again (b38bcf4, 7f1fb2f). A VBV tight enough to hold a shot to its cap shapes how the bits spread over its frames, so what was delivered scored up to 1.8 VMAF from its trial's every fourth frame, and differently on other builds of x264 (macOS) and from run to run with SVT-AV1. Shots are measured and encoded again as before; the roadmap's "no shot encoded again" holds on the test clip (counted: 0) but is not guaranteed.
  - Mixed ladders (AV1 with H.264 or HEVC rungs) are refused with grain, rather than carrying it on the AV1 rungs and coding it on the others.
- **6. Provenance through the whole job: Content Credentials for every file Montage makes, with a manifest beside MXF, Matroska, image sequences and packages,…**
  - A conformed copy: Montage has no step that writes one, so only the general `parent` signing covers it.
  - IMF and DCP packages are not signed as they are made: the package writers take no signer. The folder signing is there for them, and for montage-cli or MCP to call.
  - Redaction is checked only as the manifest definition. No test source has an assertion naming a person, and Montage cannot write one, so a redacted export is only shown valid, not shown to lack the assertion.
  - Other programs' reading of manifests beside MXF and packages stays out of reach.
- **7. 3D titles, third part: titles that move in the USD, mirrored transforms, sides exact through any lens, a track's picture textured on a face in the scene,…**
  - a transform whose mirroring changes during the clip keeps its first frame's winding. A frame whose letters change topology holds the frame before.
- **8. The last effects on the GPU, again: Patch Fill, Paint, Film Negative and Faded Colour Restore, the masked colour transforms, the composite graph's nodes as…**
  - Patch Fill and Paint strokes as passes; the composite graph's nodes as passes; tiles for frames over the budget and read-backs asked ahead; an adjustment layer's moving transform on the GPU.
- **9. Faces and chosen areas coded finer: regions of interest from tracked faces, a clip's masks and a drawn box, given to x264, x265 and libvpx through FFmpeg,…**
  - The box is typed in the Export dialog (left, top, width, height), not drawn on the Program monitor.
  - The PSNR and VMAF report is over MCP (`region_report`) only, not in the Export dialog's summary.
  - libvpx-vp9 does not hold the 1 dB on the left half (+0.09 dB): libvpx spends little of the offset at these rates in its real-time mode. It is reported, not asserted.
  - Faces are not coded finer in streaming packages (boxes and masks only), and per-shot ladders' trials do not weigh the regions.
  - SVT-AV1's own region maps, which FFmpeg 6.1 does not pass.
- **10. Live and review checked from outside: crafted RTP and RTCP into the WHIP endpoint, WHIP over HTTPS, the 512-connection eviction, chapters that follow a…**
  - Roll-up captions seen drawn by hls.js and dash.js: no screenshot test was written. Captions are still checked by reading them back.
- **11. JPEG XS checked and finished: the picture header's fields checked against SVT-JPEG-XS's own reading, a lossless decoder kept from picture to picture,…**
  - The JPEG XS tests have not run on this machine (no SVT-JPEG-XS here). JpegXs.cpp was checked only by compiling it in CI.
  - JxsWriter (raw .jxs) states no mastering display. bmx has the setters, but the order of the primaries was not checked.
  - The video support box's interlace bits are still from memory.
- **12. Montage's own leftovers: the nightlies' minor points, crafted OBUs, `test_app`'s function timeout, Encode Folders from the command line tested, tape…**
  - tape repair still reports no progress to the app (the sound cleanup's background render has no progress of its own to pass it to). `waylandGone` still compares only the display's address (a robust check needs Qt's private Wayland display; it is compiled only in the Qt 6.7+ HDR viewer, #14's area this phase). The GPU compositor's budget and sharing read through the registry (Qt 6.6+) are compiled only in CI.
- **13. Sound that lands where it was played on a busy machine: the ADR take one buffer early on macOS traced and fixed, a take placed by the device's sample counts…**
  - the macOS failure was not reproduced here: with the old placement the new busy-device test passes too (on Linux, as the nightlies never failed here), so the roadmap's "without the fix it is seen to fail once" is not shown; the cause above is reasoned from the code, and only macOS CI can show the flake gone. On GitHub's runners the feed thread may not get a raised priority, in which case the priority test shows only that the child's priority is the program's.
- **14. HDR on Linux, fourth part: the viewer saying which transfer it uses, the multiviewer's focused tile on the HDR surface, the black blending traced into Mesa,…**
  - the multiviewer's focused tile on the HDR surface. The reproducers and the Weston checks of the line run only in CI. The Mesa reproducer was run here and shows the black; the Weston one could not be run here.

## Phase 19

- **1. The last effects on the GPU, closing pass: Patch Fill and Paint strokes as passes, the composite graph's nodes as passes, tiles for frames over the budget,…**
  - Tiles for frames over the budget: such a frame is still drawn on the CPU. Tiling needs each layer's source region and every filter's reach traced back through placements, transforms and effect chains, and the read-back steps (Patch Fill's and heal's membrane, bevels, Local Contrast) need the whole picture. That is a design of its own.
  - Read-backs asked ahead: the mid-frame read-backs still finish the GPU's work, read the picture, then go on. Asking ahead would need the step split across two frames, or an asynchronous read-back with a fence, which the RHI does not offer on every backend.
  - Smooth Cut from or to an adjustment layer is still mixed on the CPU, as is the mask shown for effects other than Patch Fill.
- **2. Linux packages built in CI: a self-contained bundle and a sandboxed one, each started and checked in CI**
  - The CI job (package.yml `linux`, x86_64 and aarch64) is not added. It waits for the owner's approval of the new tools it installs: patchelf, squashfs-tools, flatpak, flatpak-builder, desktop-file-utils and appstream, Qt Shader Tools from aqtinstall, Flathub's Freedesktop 25.08 runtime and SDK, and Docker's debian:trixie image for a clean Debian 13. The draft is ready.
  - The `.AppImage` file: the AppImage runtime is published only as a rolling release, so it cannot be pinned by checksum without the owner's choice (a copy whose SHA-256 is kept in the workflow, or the runtime built from a pinned commit). Until then the folder ships as a tarball.
- **4. Every analysis in the job store, resumable: each long analysis queued, shown with its progress, stopped and picked up again after a restart**
  - loudness, stems, intelligibility, highlights and the other analyses behind `runWithProgress` stay dialog jobs: listed in the store with their progress and stoppable there, but not taken up after a restart (most are one quick pass over a sequence, not file by file).
- **5. Embedded Python with an environment for each script, its packages kept apart from the system's and from other scripts'**
  - montage-python is not installed or packaged (a package would have to carry Python's standard library beside it), so released builds use the computer's Python as before. `requires-python` in the metadata block is not checked. CI builds montage-python only where its Linux image has Python's development files.
- **6. A script editor with highlighting and completion, Lua that takes non-ASCII paths on Windows, and shell calls from scripts that do not stop the application**
  - on Windows Stop ends cmd.exe but not the programs it started (no job object).
- **8. A first-run window with a sample project whose media is free to use, and the choice of how to start**
  - the sample project has no real footage, only generated pictures and synthesised music. Phase 20's question of how to start, and its simple view, are not built; only the place for the question is held.
- **9. Proposed edits: an edit offered by a script, a tool or a later suggestion is previewed, applied as one undo step through the existing command and MCP layer,…**
  - nothing yet makes plans of its own (Phase 20's proposers); this is the plumbing and the offer, preview, use and dismiss path.
- **10. Arm builds for Windows and Linux in CI**
  - the CI jobs are not added. They wait for the owner's approval of the new builds: ci.yml `build-and-test-arm` (build and full ctest on ubuntu-24.04-arm), package.yml `windows-arm` (windows-11-arm with MSYS2 CLANGARM64: build, ctest, zip and installer) and the aarch64 row of #2's package.yml `linux`. The drafts are ready.
- **12. Montage's own leftovers: the nightlies' minor points and the small Not done notes of Phase 18**
  - the sound cleanup's background jobs report how far they have come (`cleanupProgress()`: wow and flutter from its own progress, the others by effect), and the status bar shows " · cleaning up sound N %".
  - the other small Not done notes of Phase 18 are either items of this phase (#1, #3, #13, #14) or stay as they were, `waylandGone`'s display check among them.
- **13. HDR on Linux, fifth part: other desktop compositors, the multiviewer's focused tile on the HDR surface, and what a real HDR display shows**
  - Other desktop compositors: CI's Wayland job builds only Weston, and another compositor would be a new CI tool.
  - What a real HDR display shows: no runner has one, so only Weston's screenshots say what reaches the screen.
- **15. Sound timing on real machines, second part: what Phase 18 #13 could not show here, seen on the CI runners**
  - what the runners measure has not been read yet. The step first runs on bbade19, whose macOS and Windows jobs had not finished when this was written; the log of that step will show whether the macOS take lands where it was played and what priority the children get there.

## Phase 20

- **1. Simple / Full switch: in the View menu and at the top right, remembered per user; the first launch asks once ("Just want to make a video?" or "I know…**
  - Simple's own layout (the split between its top parts and the story row) is not remembered between runs.
- **2. Simple layout: media tiles, the player, the story row, the Ideas panel, File, Edit and Help menus, and the basic shortcuts**
  - a sound effect picked from the starter pack waits in the media to be dragged where it goes; it is not placed by itself.
- **3. Story row editing: reorder, trim, split, and delete that closes the gap; music, voice and title rows beneath**
  - A story clip shows one thumbnail, not a filmstrip.
  - Clips on the music, voice and titles rows are moved and trimmed by drag but not reordered among themselves.
- **7. Background analysis on import, and one prompt for the optional model downloads with their total size, each download hash-verified and licence-checked**
  - the transcript, shot and visual analyses were run here only as "not tried", as no models were downloaded. They are Full mode's own analyses (`analyseMediaFile`).
- **9. Whole-cut recipes: Best moments, Cut to the music, a story from what is said, a theme, and a vertical short**
  - Music is not refitted to the length: the cut ends on the last beat or bar within the length and the song is cut there.
  - Best moments needs the stored liveliness, and says it cannot run until the background analysis has.
  - The vertical short's framing reads the footage when the idea is made (`findSubject` at five samples a second), the one recipe that does.
- **12. Idea cards: title, why, thumbnails and preview; Use this, Not this and Adjust; back and forward through ideas already shown; keyboard and screen reader**
  - the thumbnails are frames of the plan's first shots, not a moving preview on the card.
- **15. Starter pack and documentation: CC0 music, sound effects, titles and transitions as an optional verified download; a Simple mode section in the README and a…**
  - The starter transitions other than the dissolve are not offered in Simple, which shows only dissolves; the others would mark the clip as Full mode work. They are project data for Full mode and for later.
  - The pack ships in the repository (about 900 KB) and is built in, not an optional download.

## Phase 21

- **1. Grade graph: splitter and combiner nodes and compound nodes**
  - graphs with splitters, combiners or compounds are drawn on the CPU (the GPU draws correctors and mixers only). Layers other than colour channels (a file's extra layers) are not split.
- **2. Grade graph: alpha outputs, external mattes and a colour space per node**
  - another clip on the timeline as a matte (bin items only); a matte's key is read from its code values with nearest sampling; these graphs are drawn on the CPU.
- **3. HDR trims: master and target shown side by side, trims inside nested sequences, and every trim delivered by Export Versions**
  - the side-by-side pictures are made again when playback stops, not while it plays; a nested sequence's trims are not shown or edited from the parent's Trims panel (open the nested sequence).
- **6. Gallery: several stills in a split screen at once, HDR stills kept as half-float EXR, albums shared across projects, filters on the stills strip and…**
  - the HDR still is not shown in HDR in the Program monitor's wipe or split screen (the comparison is drawn in SDR over the HDR viewer, as before); MCP `montage_gallery` does not reach shared albums or copy stills; dragging in the lightbox moves a clip only along its own track; the live picture is not one of the split screen's cells (the divider shows it beside them).
- **7. Node thumbnails, and graphs for colour groups' pre- and post-clip grades**
  - thumbnails are drawn at the playhead (kept within the clip) after each change, not redrawn when only the playhead moves; effects are added to a group's node only by moving them in (`montage_grade_nodes` move_effect), not from the Effects browser; group graphs are drawn on the CPU.
- **8. Ambisonics to fifth order**
  - IAMF beyond third order (its reference renderer stops there); higher than fifth order; FuMa/N3D import.
- **9. Exact Y′CbCr and range conversion, measured**
  - Compare Encode's reference still comes from the scaler; the GPU viewer converts in float (worst measured below); RGB, big-endian and float formats are not affected.
- **10. Dragging primaries on the scopes**
  - HDR (PQ, HLG) and scene-referred sequences are solved on the code values the scopes show, which is right only where Color Correct works on those values; histogram and chromaticity scopes do not drag.
- **11. Dialogue match: true-stereo rooms, and the room ringing past the clip's end**
  - Playback started inside a room's tail starts silent, as playback started inside a clip with a room already did (no run-up through the clip before it).
  - A clip faded out to silence fades its tail out with it: the fade applies after the room, as the volume does.
  - The EQ display does not draw a dynamic band's gain moving as it plays.
  - EQ matching fits one EQ for the whole of each clip (no matching over time, as Dialogue Match's tone over time does).
- **12. Wow and flutter in speech; azimuth beyond two channels**
  - wow under about 1 % in speech, or found reliably without the rate. Intonation's own movement at the wow's rate (about 0.5 % of speed) is the limit, and it does not shrink with length. Wow that is not periodic (a stretched tape's drift) is not found in speech.
- **13. Leftovers**
  - Windows job objects and Arm/Linux CI jobs (need Windows or the owner's approval); the sample project's real footage, idea card previews, music refit and the 4 Dec NRPN point (designs of their own).
- **14. Colour panels: maps for the HDR palette, curves and warper, several modes per panel and default maps shipped with Montage**
  - checked against a real Hub and panels (none in the cloud build); how a panel is put in unmanaged mode is the Hub's setting, and the encoder and button numbering and display layout of each panel type are Montage's assumption until checked on hardware; trackball moves on unmanaged panels (only encoders and buttons); Arc and Wave 2 type ids are not among those the open sources list; Hue Curves on the panels.
- **15. Display calibration with a measuring probe**
  - the reference output (SDI/HDMI device) as the measured target; HDR (PQ) targets; other targets (P3, gamma 2.2); spectral correction choice in the UI (passed as the user's own arguments); a real probe (CI has none).
- **16. Speech and stem separation with openly licensed models**
  - CI fetches the speaker model and English's DME model only; the other languages' models are tested here only with the many-language checkpoint.

## Phase 22

- **1. USD composition arcs and USD written again with its layers**
  - the solved scene's USD export with referenced models (commit 416b883) has no test of its own; there is no command to write a read USD stage again on its own (it is reached through the camera solve's USD export).
- **2. Splats lit and shadowed by the scene's lights, and splat scenes exported**
  - splats take a clip's own light (and its scene's shadows), not the lights of other models' files; a lit splat is lit as a flat surface (no light through it, no harmonics re-lit per light).
- **5. A 3D scene view**
  - the view is not reachable over MCP (it sets ordinary parameters, which MCP sets directly).
- **6. Open physically based materials on 3D titles and models, with a clip or still as any texture input**
  - OpenPBR's subsurface, fuzz and thin-film lobes and the specular's anisotropy are not drawn; transmission is thin (what is behind shows through unbent, its colour as a share of coverage, not tinted per channel); lights reach an open surface as they reach the metallic-roughness model (no area lights).
- **8. Restoration: patches on a planar track, slanted and wandering scratches, two-frame dirt, marks through the picture's moves**
  - the tests key the plane's corners as a track writes them, not the Track button's own tracking of the patch's footage; Rolling Shutter Repair is in the mapping but not in the test.
- **9. Faces over time: eyelids, gaze, a steadied mesh; lip sync for every face**
  - two faces dubbed with the lip sync models are not rendered in the tests (no models in the test build: each face's choice and track are tested, not the drawn mouths). Blinks and gaze turns are not shown in the UI or MCP, and the steadied mesh is used by Lip Sync's smoothing only (not Face Shape or Look at Lens).
- **11. Sky Replacement: a steadied matte, and the new sky reflected in water**
  - the water area is a box with soft edges, not a drawn mask.
- **12. Vector animation: packaged Lottie, live text in installed fonts, fuller shape layers**
  - rectangles' keyed sizes are not in the test (they were carried before); the shape features are Montage's Shape generator's (shape layers inside Lottie files are drawn by ThorVG as before). (The Inspector's Add Dash and Remove Dash buttons: tested in Phase 23 item 13.)
- **14. Layered vector artwork (SVG and PDF) as clips and editable titles**
  - the composite is within one code value except at a few antialiased edges (two at most), where the flat drawing's 8-bit blending and the layers' own rounding differ; the media bin's Import Layers as Sequence is not tested. (The MCP path: tested in Phase 23 item 13.)

## Phase 23

- **2. Conform Check: the reference in step as a wipe or a difference; takes looked up by their picture**
  - the take index lives in memory only (not saved with the project or between sessions); the Source monitor does not play the reference (the Program monitor does, as above).
- **3. Script view: two takes side by side, script revisions in their colours, notes per line, lines found again when a take is transcribed, and the script typed…**
  - a wavy line where a take's angle is off the speaker (the take's camera is not known to point at anyone); locked pages and A-pages when a revision adds lines (pages are laid out afresh); revision marks are per block, so a one-word change stars the whole speech; while typing, a cue on the last line counts as one before its speech is written, and plain text is classified by the Fountain rules.
- **4. Nest In to Out keeps transitions across In and Out, empty-ending ranges, locked tracks and the outer tracks' settings**
  - a range whose differently mixed sound tracks use sends, feed different buses, or are mixed in a surround layout is still refused (nest those tracks on their own); a nested insert's plug-in latency is not compensated across the nest.
- **5. Track groups that hold folders; a group's switches set per track**
  - OTIO has no track folders, so a group holding a folder is written there as the tracks' group.
- **6. Three more camera log curves with published formulas (S-Log2, the first F-Log, and I-Log)**
  - no OpenColorIO interop ids for the three (OCIO's config names none for them).
- **8. Captions follow shot changes found inside clips; EBU-TT-D metadata; IMSC 1.3**
  - a check that starts before a clip's footage has been looked at reports without it until the look ends (the panel refreshes then).
- **9. Regenerated words timed from their own sound; transcript translation**
  - words said without a pause between them are placed by speech-to-text's own word times or the letters (tens of milliseconds, not 20); CI does not fetch the translation models (a workflow change needs the owner's OK: `scripts/fetch-models.sh models --translation` and MONTAGE_TRANSLATION_MODELS=models/translate would run the translation tests).
- **10. Camera metadata: the remaining DNG opcodes, opcode lists on linear DNGs, framing decision lists inside camera files, DPX header fields**
  - X-Trans mosaics' FixBadPixelsList (passed over, as before); exported DPX headers carry no creation time or sequence length (so that segmented and resumed renders write the same bytes).
- **11. MLV: dual ISO merged into one picture, focus pixels removed, LZMA and delta compressed files read**
  - dual ISO recorded in alternate frames; detection only from the first frame (no switch in the Inspector); no focus pixel maps are shipped (the user puts the camera's map beside the file or in the data folder); MJPEG and H.264 MLV classes.
- **12.**
  - the keypad's key codes are taken to arrive as the keyboard's ordinary key presses (its keyboard interface), not over the HID report the jog wheel uses; the dynamic trim's speed is applied on a 20 ms timer, not frame-locked to playback; Sort does not reorder clips across tracks of different kinds at once (a selection's first video track is sorted, its audio following as linked).
- **13. Montage's own leftovers**
  - the keymap presets named after other editors' layouts keep their names (they are what users choose them by); the media bin's Import Layers as Sequence menu item is still untested; the other Phase 22 Not done lines are not small.
- **14.**
  - not checked against camera files (no samples)

## Phase 24

- **1. IMF with several segments: a composition of more than one segment (reels or acts), written and read back, with supplemental packages that replace one segment**
  - A replaced segment always takes the earlier composition's segment layout (no new cut points in the same supplemental).
  - The farm's JSON round trip of the segment settings has no test of its own (those functions are internal).
  - Segments are cut at whole frames of the composition. Sound or text that would need a cut inside an edit unit is refused, not moved.
- **2. Interop DCPs and 4K stereoscopic DCPs: the older Interop packaging beside SMPTE, and left and right eyes at 4K**
  - Interop encryption (its older key and KDM formats) and signed Interop compositions; Interop at 30 fps or HFR other than 48; MXF-wrapped Interop timed text (Interop subtitles and closed captions are XML beside their font, as servers read them).
- **3. More pulldown cadences (2:3:3:2, 2:2:2:4, Euro 2:2 at 25 from 24) and interlaced deliveries with the field order flagged; burn-ins and captions placed at…**
  - cadences beyond these four; a drop-frame timecode burn-in on 29.97 pulldown deliveries (they burn non-drop, as 2:3 did before).
- **4. IAMF with picture in the same file, Opus and AAC coding, and demixing parameters**
  - Recon gain is not written (the layers carry none; the reference decoder plays them as the test describes).
  - The MP4 with a picture is not played through the reference decoder: its MP4 reader takes a file of sound alone (it reads every track's sample tables as the sound's and fails on the video track). The picture file is checked by FFmpeg's reader and the decoder here.
  - FFmpeg's IAMF demuxer checks still need FFmpeg 7.1 or newer, as before.
- **5. Expressions and easings carried through interchange**
  - OpenFX interchange (named in Phase 7 #14) has no file format of its own to carry them in.
- **6. ADM import in full: frame-wrapped and multi-track files, compressed serial ADM, and every programme in a file offered**
  - Export still writes clip-wrapped single-track files; frame wrapping and several tracks are written only by the tests (and are there for an export option).
  - The import dialog's programme choice is not driven by an app test (the choice itself is tested through `importImf` and MCP).
  - Not checked with the EBU ADM renderer here (no MONTAGE_TEST_EAR on this machine); the ADM read is the one the existing ear checks cover.
- **7. Open DAW project exchange, both ways**
  - Media is referenced, not embedded, on export (embedded media is read).
  - The format has no fade shapes: imported fades are Montage's equal-power crossfade, and a crossfade written as linear comes back equal-power.
  - Reversed and speed-ramped clips are written forwards at their average speed (with a warning). Nested sequences' sound is left out (with a warning); render it first.
  - Not carried: tempo automation (a beat session is read at its first tempo), mute automation, sends and plug-ins on channels.
  - A sound clip moved in the DAW moves alone: its linked picture does not follow.
  - No MCP tool or `montage-cli` command yet; the File menu items are the way in.
- **8. Camera RAW video in IMF, and lossy HTJ2K with rate control**
  - A graded Application #5 master of a display-referred sequence still goes through the display picture (its grade was made there).
  - Lossy HTJ2K rate control is per frame (a constant cap each frame, as the JPEG 2000 IMF profiles ask), not spread over a GOP or a buffer.
  - Supplementals of ungraded display-referred Application #5 masters made before this change are compared frame by frame against what is rendered now. The new rendering can differ slightly, so such frames would be coded again rather than reused.
- **9. Broadcaster ingest profiles for long-GOP joins**
  - MPEG-2's closed GOPs end IBBPBBPBBPBP (FFmpeg's MPEG-2 encoder cannot code backward-only B-pictures at the start of a closed GOP, so the last anchor comes sooner instead); no UI or MCP for ingest deliveries yet (the engine API only); the profiles are Montage's three, not a broadcaster's published list.
- **10. HDR quality scoring and per-shot live ladders**
  - AV1 live rungs keep their rate (SVT-AV1 in low delay holds no peak, so a raised rate could pass it); the per-shot gain with x264 is modest next to x265's; no UI or MCP switch for per-shot rungs yet (LiveSettings only). CI needs network access to raw.githubusercontent.com at configure time for the HDR models (a configured build keeps them and does not fetch again).
- **11. VVC encoding and xHE-AAC decoding**
  - neither round trip ran here (this machine's FFmpeg is 6.1.1: no VVC decoder, no libvvenc, no USAC); the packaged FFmpeg (scripts/build-ffmpeg.sh) is not built with VVenC, so the packages have the VVC decoder and USAC but not the VVC preset. CI would need: VVenC (a pinned release, BSD-3-Clause-Clear, its licence file in the package's share folder and a THIRD_PARTY_NOTICES row) built into scripts/build-ffmpeg.sh with --enable-libvvenc; a Linux CI FFmpeg of 7.1 or later for the decode paths; and an xHE-AAC fixture (made once with an Apache-2.0 libxaac encoder) for `MONTAGE_TEST_XHE_AAC`. No CI workflow was edited.
- **12. ST 2094-60 dynamic HDR metadata and ST 2120-1/2134 time labels, written and read**
  - the informative example in ST 2094-2 (Table B.5) is not consistent with itself: it states a set length of 151 bytes where its items come to 243, and its bytes for HDRDiffuseWhite (021D) and HDRLevelForSDRExtendedRangeMax (03FB) are not its stated values 721 and 1007 (Montage writes the true length and the values). ST 2134's assertion that each segment starts strictly after the one before ends is not met by contiguous labels (Montage's segments abut, as its labels do). ST 2120-1 asks for attribute names unique across a label's items; ST 2134's ItemDuration appears in two items, and Montage keeps ST 2134's names. An index of more than 5,957 frames (one segment) is refused. No UI or MCP options yet (ExportSettings only); the DMCVT file is a sidecar, not muxed into the delivery's own MXF. FFmpeg's MXF reader does not know ST 2134's TLCTrack class and warns that it cannot resolve that material track (it reads the data track all the same).
- **13. One plug-in host per plug-in instance, and sidechain keys for every plug-in format**
  - Isolation::PerInstance is not made the default (one shared host stays the default); ARA plug-ins stay in Montage's process
- **14. Montage's own leftovers**
  - speech wow detection still takes time proportional to the square of the voiced length (nightly 13 Dec, TapeRepair.cpp); the Y′CbCr splitter switched off and Phase 23's untested Import Layers as Sequence menu item are left as they were; no test feeds `alignedTracks` a file past its budget (it would need a 2 GB file).
- **15. Several sound devices at once, and a sampler's per-slot outputs and clock sources**
  - other devices must be of the first one's driver (one host); the rate a device is followed at comes from callback times, not hardware timestamps, so the alignment is as good as the computer's timer (within a sample here); a sampler slot's device output is not taken by the monitoring section's own processing (it bypasses it).

## Phase 25

- **1. Render-farm nodes as services, with capability limits and job notifications**
  - The services were checked as files and commands (`--print-service`) and by killing and starting the node by hand; a real systemd, launchd or Windows service manager starting it at boot and again after a crash needs those machines (nothing here runs a service manager). The Windows service code builds only in CI's Windows job and was not run.
  - On Windows the farm server's key stays in the service's command line, which the service manager shows to administrators only.
  - GPU limits are what the node says (`--gpu no`), not a check of the GPU's memory or kind; the memory a job needs is an estimate, not measured.
- **2. A shared, self-hosted job database for the farm on the local network**
  - The connection is not encrypted (TLS): the key never crosses the network, but jobs, projects and paths do in the clear; keep the farm server on a trusted network.
  - One server: no replication or fail-over to a second database; a node's job outputs and media still go to storage every node reaches (a share), as before.
  - Nothing here ran the server and nodes on separate computers; the tests use several clients and nodes on one.
- **3. The assistant's plan-and-approve mode: the plan shown first, each step approved, one-click revert**
  - a step is one model turn chain, not a fixed list of tool calls, so a model that does more than the step asks within it is not stopped (the step's undo step and the revert still cover it); the plan cannot be edited in the panel (ask the assistant for a new plan).
- **4. Project history: browse, compare and restore saved versions, built on the existing snapshots**
  - versions are kept per computer in the recovery folder, not beside the project (a project moved to another computer starts its history again); a version is the whole project file, not a difference from the last.
- **5. Depth for reframed, 360°, stereo and nested clips, and depth on the GPU**
  - the analysis rate on a real GPU is not measured here (the "more than 30 frames a second" from Phase 24's notes needs a real card; on llvmpipe the GPU path is slower than ONNX Runtime). The network's steps are plain loops (no tiled matrix multiplies or shared-memory convolutions) and each frame is a run of its own, waited for; batching frames and faster kernels are the next step for speed. Follow Focus still refuses 360° clips (its tracking is on the flat picture). A nested sequence's depth is composited by frame coverage and opacity, not the clips' alpha, and ignores blend modes and transitions inside it.
- **6. Review viewers shown following and brought back, with client edits kept while following**
  - in Remote Grading the client's own project edits (grades) are still replaced by the colourist's next change while following (PROGRESS "not locked while following"); only notes are kept on their frame. Locking or merging the client's edits is a larger change to the patch protocol and was left.
- **7. WHEP playback, Media over QUIC, MXL and ADM-OSC**
  - Media over QUIC (MOQT): not started. The system's OpenSSL here is 3.0, which has no QUIC; a QUIC stack such as picoquic with picotls (both MIT, so GPL-compatible, and fetchable at configure time as libdatachannel is) would be needed, and the MOQT drafts are still changing message by message. The test's "Media over QUIC subscriber within a stated delay" is not met.
  - MXL as a Capture source (`mxl://domain/flow`): the reader is there (and tested) but Capture does not open MXL flows yet. MXL's event flows (ST 2110-41 data) and its RDMA fabrics are not used. The packages do not carry libmxl yet (Linux and macOS packaging would need `scripts/build-mxl.sh` and the library beside the program).
  - The WHEP player sends no trickle ICE (PATCH): it gathers all its candidates first, as the review server expects. It has been played against Montage's own review server only.
  - ADM-OSC's listener side only: Montage does not send its objects' positions to an ADM-OSC controller as they move (positionMessages makes the messages; nothing sends them yet).
- **8. Montage's own leftovers**
  - Linux CI keeps Ubuntu's FFmpeg 6.1, so there both tests check only the "needs FFmpeg 7.1" messages.
  - of the 17 December findings, the gyro trailer's memory (8: up to 1 GiB read into samples), a `.lottie` package's images embedded once per asset (8), the window's thread blocked by aligning words, shot detection for caption tracks and camera detection (21), and the minor findings other than those above (all listed in the nightly report). The gyro coefficient clamp has no test of its own (the gyro tests pass through it). PortAudio's times are only as good as the host API's: some report zero, and those fall back to the callback's own time.
  - the Windows declarations could not be built or run here (no Windows toolchain or card), so the output's other transports (the network ones, ST 2110) are what Windows has. What CI would need: a Windows runner job that builds `DeckLinkOutput.cpp` with the Windows declarations, and a card (or the vendor's own stand-in driver) to run against. The real cards' field order and SD timing need checking on hardware. ST 2110-20's interlaced sending writes the even lines as the first field, which is wrong for 525-line lower-field-first modes (another item's area; noted, not changed).
  - a plug-in that wants them renders with Buffers or on the CPU. In a plug-in host process (Plug-in Hosting on) OpenCL is used only when that process renders with the GPU at all.
  - † Kernel bypass has been run on the loopback only (AF_XDP in copy mode, the closest stand-in here): a real network card in zero-copy mode, a switch, and a narrow receiver (or a PTP-locked analyser) checking the timing on the wire need real hardware. Multicast through bypass is built (the mapped MAC) but not tested on a network.
  - † Interoperation was tested against streams made to the published layouts by hand, not against other makers' equipment or captures from it.
  - † Narrow timing on the wire: a user-space sender keeps it only while the machine does not hold its thread up (here most frames carry a hold-up, caught up within CMAX but past VRX_FULL); a dedicated core, or the network card's own launch-time pacing, would be needed for every frame. Not measured on macOS or Windows (the same loop, its sleep margin growing to their coarser timers, Windows' ~15.6 ms).
  - No kernel bypass on macOS or Windows (no AF_XDP); the setting is kept and falls back with the reason.
  - the review by native speakers itself needs people: no translation is marked finished, and the drafts are machine drafts (Opus-MT), often with the wrong word for an editing term; 339 texts across the seven languages still have no draft (the model's draft failed the checks or came out garbled twice; 66 garbled drafts already in the files, mostly film-dialogue lines, were taken out). The checks are Montage's reading of Qt Linguist's (Qt has no command-line validator to run them with). CI does not draft (the models are 500 MB and drafting a language takes many minutes), so a new text stays untranslated until someone runs `scripts/draft-translations.sh`; the test checks only what is in the files. At the phase's end (58d4c0c) lupdate on the committed sources found no texts newer than 22af767's, and draft-interface run again over the texts still without a draft made none (the counts above stand); every file still passes check-interface.

## Phase 26

- **1. Fuzzing every reader of outside files**
  - a run is 30 to 60 seconds a target, here with the GCC driver and in CI with libFuzzer. Not all readers were fuzzed this way: those inside FFmpeg (its demuxers and decoders) and the other libraries' readers are fuzzed by their own projects; Montage's fuzz targets reach them only through Montage's own readers.
- **2. Memory and undefined-behaviour checks in CI, and every listener checked**
  - NMOS IS-10 authorization: the node's IS-04/IS-05 APIs route the output but take no key.
- **3. Undo and redo proven by random edits**
  - Commands that open a dialog (Speed…, Project Manager…, and the like) and the inspector's own controls are not in the random set; their edits go through the same `EditorState::edit` the test drives.
- **4. Old projects open and render as before**
  - The stored frames are this build's renders of each phase's project, not each phase's own renders: building the old renderers was not attempted, so a change in rendering between a phase and now that is already in these references is not caught (later changes are).
- **5. Large projects stay quick: a generated three-hour project (10,000 clips on 40 tracks, every picture clip graded with keyframed exposure, every sound clip…**
  - saving a project this size writes 49 MB of indented JSON on the window's thread (about 3 s here), and the recovery copy kept for Project History writes it again on each save; the live autosave one second after an edit also serialises the whole project on the window's thread. These are counted (BytesWritten) and bounded by the test, not made faster. Under valgrind the test stops at its time bound on opening (no memory errors up to there).
- **6. Long runs leak nothing**
  - of the review's ways out, only the SRT stream's viewers are in the soak (the browser review's and Media over QUIC's are not); the eight hours are of the loop's clock, played as fast as this computer renders.
- **7. A Linux package**
  - x86_64 only (no aarch64 AppImage); tried on Ubuntu 24.04 only, not on a clean other distribution; a system without the `fuse3` package needs `--appimage-extract-and-run`.
- **8. The first run and a model manager**
  - the transcription (whisper) models of the Transcribe dialog have their own download there and are not in the manager's list; the manager does not show download speed or time left.
- **9. Crash reports kept on this computer, and a safe start**
  - macOS's own crash reporter and Windows Error Reporting are not asked for their reports; Windows stacks are module+offset without symbols; a crash on a thread whose stack has overflowed (other than the main thread's) may not be written (only the main thread has a stack for the handler); no menu item or desktop action restarts in safe mode (only `--safe-mode`, Shift, or two crashes in a row).
- **10. Accessibility and the keyboard everywhere**
  - The panels' own keys are a table in `Keymap.cpp` kept beside the panels' key handling by hand, not read from it.
  - Not tried with a screen reader; the names and roles are checked through Qt's accessibility interfaces.
- **11. Live and review leftovers: Media over QUIC, Remote Grading keeping the client's own edits, project history beside the project**
  - Media over QUIC on Windows (picoquic's Windows socket loop is not built here; the option is off there); only the group being published is kept for new subscribers (no FETCH of past groups); subscriptions are open-ended (ranges with an end are refused); no PUBLISH_NAMESPACE, relays or WebTransport (so no browser plays it); MOQT drafts change, and this speaks draft 23 only.
- **12. Depth and GPU leftovers from Phase 25 #5**
  - the batches were measured on software GPU drivers only (llvmpipe and lavapipe), so the time saved on a real GPU is not known.
- **13. Nightly leftovers**
  - the head-locked pair in an ambisonic sequence's mix (a field has no place for sound that does not turn; it is left out there, as before).
  - a real card on Windows has not been tried (no card here)
- **15. Beta notes and the manual in the app**
  - the manual is English only and has no pictures.
  - a stack overflow on a worker thread leaves no crash report (only the main thread has a stack for the handler); the farm's key proof is still version 1; PSDs over 268 million pixels are refused; model packs are hashed, and Remote Grading merged, on the window's thread.

## Phase 27

- **1. The window fits the screen**
  - dialogs (item 10); a window narrower than 1,280 pixels is not tested.
- **3. Controls that can be seen**
  - in right-to-left languages the arrow of a button with a menu has its room on the right.
- **4. The interface's main words right in every drafted language**
  - a speaker's check of any language; plurals and the rarer texts (most dialogs' explanations, seldom used effects' controls) are still Opus-MT's drafts. (The words that could not be translated yet are under item 15.)
- **5. The Colour workspace opens ready to grade**
  - the other grading effects (HDR Palette, Hue Curves, Colour Slice, qualifiers) stay in the Inspector.
- **6. Playback told and kept smooth**
  - effects whose work does not depend on the picture's size are not helped.
- **7. Saving never holds the window**
  - the copy of the project a render queue job, a background job (a package, a consolidation) or Save a Copy for Another Editor starts from is still written on the window's thread, once, as it is asked for; a save that never ends still cannot be cancelled: the window waits for it when it is closed, and the timed versions wait behind it (the recovery copy does not).
- **8. A quick start**
  - the panels out of sight are still made at the start, as saved layouts, menus and tests look for them there; linking the program's libraries is about a tenth of the start; the start from a cold disk, and the times on macOS and Windows, are not measured.
- **9. Everyday footage**
  - the files are made with FFmpeg to behave like cameras' and phones', no clip from a real one was tried; the older colourist is this version's project with the marks taken out, not an older Montage; OpenFX threads were tried with the test plug-in only; a variable clip can hold its last frame for one frame more where its sound runs on past it; a variable clip with B-frames and no sound may lose the end of its last frame; now and then a wandering clip has a frame that no timeline frame is nearest to, so it is not shown.
- **10. Every dialog fits a small laptop**
  - the system's own file dialogs; a screen lower than 680 pixels is not tested.
- **11. The export dialog leads with what most people need**
  - the guesses for quality-based codecs were checked on painted footage, not on a camera's; a hardware encoder's size is the least sure of them; AV2 and JPEG XS exports do not tell the size written so far.
- **12. A manual with pictures**
  - pictures in the light theme or in other languages (they show the English interface).
- **13. The Linux package on other distributions, and for aarch64**
  - the aarch64 job runs no unit tests; no real desktop session on another distribution was tried, and no Arm computer but GitHub's.
- **14. Crash reports from any thread, and the transcription models in the model manager**
  - on Linux a thread a library starts with a system call rather than through the C library, or one that sets a handler stack of its own, is as it was; on macOS a thread begun before Montage's first line is not covered. The macOS and Windows parts are compiled and run by CI only.
- **15. What this phase and the nightly reviews leave**
  - no speaker has checked the table. Still English in every language: the sentences of details in Compare, Merge and Conform Check, "Person 3" for a face not named (rules match it by text), a render node's limits, names for screen readers made from an object's name.
  - 63 texts whose drafts broke the rules (30 Arabic, 22 Russian, 11 in the others) are in English in that language until drafted again; the lists hold what was found by searching for likely words, not by a speaker's reading.
  - nodes and copies of Montage from before this phase still render newer projects without a word, as they cannot be changed; Type 3 (bitmap) fonts in PDFs are drawn as letters of a substitute font; pictures of over 268 million pixels are refused, whatever their format.
