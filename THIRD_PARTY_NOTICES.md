# Third-party notices

Montage is free software under the GNU General Public License, version 3 or (at your option) any later version
([LICENSE](LICENSE)), with the additional permission in [LICENSE-EXCEPTION](LICENSE-EXCEPTION). It includes, or is
built with, the work of others, listed here with their licences.

Montage's packages (the macOS disk image, the Windows installer and zip) also carry a `licenses` folder: the licence
files of every library the package bundles, an index of them (`BUNDLED.txt`, with each library's version and where its
source comes from) and the exact FFmpeg configuration. In the app, Help › Licences… shows this file and opens that
folder. The source code for each release, including every bundled library's, is attached to the release on GitHub.

## Licensed technology

This product includes Gain Map technology under license by Adobe. Montage reads and writes HDR stills with gain maps
(`src/media/GainMap.cpp`: JPEG with a gain map, its metadata as Adobe's gain map XMP and as ISO 21496-1) under the
licence Adobe offers with its Gain Map specification; its terms are Adobe's, as published with the specification.

## Code and data ported into Montage's source

| Component | Where in Montage | Licence | Notice |
|---|---|---|---|
| [lensfun](https://github.com/lensfun/lensfun) library: guessing a lens's focal lengths and aperture from its name, and its Hermite interpolation | `src/core/LensProfile.cpp` | LGPL-3.0 | Copyright (C) 2007 Andrew Zabolotny and the lensfun contributors. [LICENSES/LGPL-3.0.txt](LICENSES/LGPL-3.0.txt) |
| [lensfun](https://github.com/lensfun/lensfun) database: lens profiles used in a test fixture | `tests/data/lensfun/test-lenses.xml` | CC BY-SA 3.0 | The lensfun database contributors. Not part of the packages |
| [llama2.c](https://github.com/karpathy/llama2.c) stories260K: a tiny language model used to test the language model plumbing (as llama.cpp's own tests do) | `tests/data/llm/stories260K.gguf` | MIT | Copyright (c) 2023 Andrej. [tests/data/llm/LICENSE](tests/data/llm/LICENSE). Not part of the packages |
| [blackmagic-misc](https://github.com/smunaut/blackmagic-misc): the Speed Editor's HID protocol and authentication | `src/control/SpeedEditor.cpp`, `.h` | Apache-2.0 | Copyright (C) 2021 Sylvain Munaut. Translated to C++. [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt) |
| [CommandPost](https://github.com/CommandPost/CommandPost) `hs.blackmagic`: the Speed Editor's key and light codes | `src/control/SpeedEditor.cpp`, `.h` | MIT | [LICENSES/MIT-CommandPost.txt](LICENSES/MIT-CommandPost.txt) |
| [Hammerspoon](https://github.com/Hammerspoon/hammerspoon) `hs.tangent` and [CommandPost](https://github.com/CommandPost/CommandPost): the Tangent Hub (TUBE) message ids and fields | `src/control/Tangent.cpp`, `.h` | MIT | [LICENSES/MIT-Hammerspoon.txt](LICENSES/MIT-Hammerspoon.txt), [LICENSES/MIT-CommandPost.txt](LICENSES/MIT-CommandPost.txt) |
| [misaki](https://github.com/hexgrad/misaki): English grapheme-to-phoneme rules | `src/core/G2p.cpp`, `.h` | Apache-2.0 | Copyright the misaki authors (hexgrad). Ported to C++. [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt) |
| [EdgeTAM](https://github.com/facebookresearch/EdgeTAM): learned constants of the memory bank | `src/media/EdgeTamConstants.inc` | Apache-2.0 | Copyright Meta Platforms, Inc. and affiliates. [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt) |
| [pyaaf2](https://github.com/markreidvfx/pyaaf2) 1.7.1: the AAF MetaDictionary | `src/core/AafMetaDictionary.inc` | MIT | [LICENSES/MIT-pyaaf2.txt](LICENSES/MIT-pyaaf2.txt) |
| [pyavb](https://github.com/markreidvfx/pyavb) 1.4.0: its reader of Media Composer bins (the file's object table and the layout of each class read), rewritten in C++ | `src/core/AvidBin.cpp`, `.h` | MIT | Copyright (c) 2022 Mark Reid. [LICENSES/MIT-pyavb.txt](LICENSES/MIT-pyavb.txt) |
| [pyavb](https://github.com/markreidvfx/pyavb): its sample bin, used in a test fixture | `tests/data/avb/test_file_01.avb` | MIT | Copyright (c) 2022 Mark Reid. [LICENSES/MIT-pyavb.txt](LICENSES/MIT-pyavb.txt). Not part of the packages |
| [Oswald](https://github.com/googlefonts/OswaldFont): the variable font (weight axis 200 to 700, with named instances) from Google Fonts, used in a test fixture | `tests/data/fonts/Oswald-wght.ttf` | SIL OFL 1.1 | Copyright 2016 The Oswald Project Authors. [LICENSES/OFL-1.1-Oswald.txt](LICENSES/OFL-1.1-Oswald.txt). Not part of the packages |
| [Practical-RIFE](https://github.com/hzwer/Practical-RIFE) 4.26: the network graph (without weights) | `src/media/rife-4.26.onnx` | MIT | [LICENSES/MIT-Practical-RIFE.txt](LICENSES/MIT-Practical-RIFE.txt) |
| [Spleeter](https://github.com/deezer/spleeter): the separation network graphs (without weights) | `src/media/spleeter-*stems.onnx` | MIT | [LICENSES/MIT-spleeter.txt](LICENSES/MIT-spleeter.txt) |
| [Bandit v2](https://github.com/kwatcharasupat/bandit-v2): the dialogue, music and effects network graph (without weights), and the script that builds it, transcribed from the authors' code | `scripts/gen-bandit-graph.py`, `src/media/bandit-v2-eng.onnx` | Apache-2.0 | Copyright Karn N. Watcharasupat, Chih-Wei Wu and Iroro Orife. [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt) |
| [Asteroid](https://github.com/asteroid-team/asteroid) 0.4.0: Conv-TasNet (the speaker separation network graph, without weights), and the script that builds it, transcribed from its code | `scripts/gen-convtasnet-graph.py`, `src/media/convtasnet-libri2mix-16k.onnx` | MIT | Copyright (c) 2019 Pariente Manuel. [LICENSES/MIT-asteroid.txt](LICENSES/MIT-asteroid.txt) |
| [AP-BWE](https://github.com/yxlu-0102/AP-BWE): the speech bandwidth extension network graph (without weights), and the script that builds it, transcribed from the authors' code | `scripts/gen-apbwe-graph.py`, `src/media/apbwe.onnx` | MIT | Copyright (c) 2023 Ye-Xin Lu. Modified (rewritten as ONNX graph construction). [LICENSES/MIT-AP-BWE.txt](LICENSES/MIT-AP-BWE.txt) |
| [Video Depth Anything](https://github.com/DepthAnything/Video-Depth-Anything) Small, with its [DINOv2](https://github.com/facebookresearch/dinov2) encoder and the temporal attention of [AnimateDiff](https://github.com/guoyww/AnimateDiff): the steady video depth network graphs (without weights), and the script that builds them, transcribed from the authors' code; and its windowed inference (overlap, key frames, scale and shift alignment) | `scripts/gen-vda-graph.py`, `src/media/vda-small-*.onnx`, `src/media/VideoDepth.cpp`, `src/render/VideoDepthGpu.cpp` (the same network as GPU compute steps) | Apache-2.0 | Copyright 2025 ByteDance; Meta Platforms, Inc. and affiliates; the AnimateDiff authors. Modified (rewritten as ONNX graph construction, C++ and GPU compute steps). [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt) |
| [MuseTalk](https://github.com/TMElyralab/MuseTalk) 1.5, with the autoencoder of [sd-vae-ft-mse](https://huggingface.co/stabilityai/sd-vae-ft-mse) and the encoder of [Whisper](https://github.com/openai/whisper): the lip sync network graphs (without weights), and the script that builds them, transcribed from the authors' code, the [diffusers](https://github.com/huggingface/diffusers) and [transformers](https://github.com/huggingface/transformers) model classes they use and [librosa](https://librosa.org)'s mel filter bank; and MuseTalk's sound window, face crop and blending | `scripts/gen-lipsync-graphs.py`, `src/media/lipsync-*.onnx`, `src/media/LipSync.cpp` | MIT; diffusers and transformers Apache-2.0; librosa ISC | Copyright 2024 Tencent Music Entertainment Group; 2022 OpenAI; The HuggingFace Team; 2013–2026 librosa development team. Modified (rewritten as ONNX graph construction and C++). [LICENSES/MIT-MuseTalk.txt](LICENSES/MIT-MuseTalk.txt), [LICENSES/MIT-whisper.txt](LICENSES/MIT-whisper.txt), [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt), [LICENSES/ISC-librosa.txt](LICENSES/ISC-librosa.txt) |
| [Liberation Sans](https://github.com/liberationfonts/liberation-fonts) 2.1.5 (Regular): the font a DCP's subtitles are drawn in, carried in its timed text track file | `src/resources/fonts/LiberationSans-Regular.ttf` | SIL OFL 1.1 | Copyright (c) 2010 Google Corporation with Reserved Font Arimo, Tinos and Cousine; Copyright (c) 2012 Red Hat, Inc. with Reserved Font Name Liberation. Unmodified. [LICENSES/OFL-1.1-Liberation.txt](LICENSES/OFL-1.1-Liberation.txt) |
| [libomtnet](https://github.com/openmediatransport/libomtnet): the Open Media Transport protocol as it implements it (frames, commands, the sender's and receiver's exchanges, names, DNS-SD and the discovery server's XML), rewritten in C++ | `src/media/Omt.cpp`, `.h`, `src/media/OmtDiscovery.cpp` | MIT | Copyright (c) 2025 Open Media Transport Contributors. [LICENSES/MIT-libomtnet.txt](LICENSES/MIT-libomtnet.txt) |
| [spz](https://github.com/nianticlabs/spz): the SPZ file format for Gaussian splats as its library reads and writes it (the header, the packing of each attribute, the smallest-three rotations and the harmonics' quantisation), rewritten in C++ | `src/media/Splats.cpp` | MIT | Copyright (c) 2024 Niantic Labs; 2025 Adobe Inc. [LICENSES/MIT-spz.txt](LICENSES/MIT-spz.txt) |
| [libiamf](https://github.com/AOMediaCodec/libiamf) 1.1.0: the reference renderer's ambisonic decoders to stereo (coefficients) | `src/render/Iamf.cpp` | BSD-3-Clause-Clear | Copyright (c) 2022, Alliance for Open Media. [LICENSES/BSD-3-Clause-Clear-libiamf.txt](LICENSES/BSD-3-Clause-Clear-libiamf.txt) |
| [libaom](https://aomedia.googlesource.com/aom/) v3.15.3: its film grain synthesis's Gaussian sequence (`gaussian_sequence` in `av1/decoder/grain_synthesis.c`, a table of 2048 values) | `src/render/Av1GrainTable.inc` | BSD-2-Clause | Copyright (c) 2016, Alliance for Open Media. All rights reserved. [LICENSES/BSD-2-Clause-libaom.txt](LICENSES/BSD-2-Clause-libaom.txt) |
| [Universal Category System](https://universalcategorysystem.com) v8.2.1: its categories, subcategories, CatIDs, explanations and synonyms, and the script that converts its list | `scripts/gen-ucs.py`, `src/core/UcsCategories.inc` | Public domain | A public domain initiative by Tim Nielsen, Justin Drury and Kai Paquin |
| [OPUS-MT](https://github.com/Helsinki-NLP/Opus-MT) models: first machine drafts of the interface's translations, marked unfinished until a translator checks them; and the models Translate Track and Translate Transcript run on the user's computer (downloaded there, or fetched ahead by `scripts/fetch-models.sh --translation`, English to and from German, pinned to their revisions and SHA-256s; never bundled) | `translations/montage_*.ts`; the models' names, revisions and SHA-256s in `src/media/TranslationModels.inc` | CC-BY-4.0 (the models) | Jörg Tiedemann and Santhosh Thottingal, OPUS-MT, University of Helsinki. Drafts made with `montage-cli draft-interface` |
| [SCOWL](http://wordlist.aspell.net/) word lists | `src/resources/dict/` | SCOWL licence (permissive) | Copyright 2000-2018 Kevin Atkinson; the notice is kept at the top of each list |
| The starter pack's music and sounds: *Bossa nova* by Joth, *Chill lofi* by omfgdude and *Happy lullaby* by cynicmusic ([OpenGameArt](https://opengameart.org)), *Door closing* from Kenney's [RPG Audio](https://kenney.nl/assets/rpg-audio) pack, and *Applause* by sandermotions ([Wikimedia Commons](https://commons.wikimedia.org/wiki/File:277021_sandermotions_applause-2.wav)), recordings made by people | `src/resources/starter/media/` | CC0-1.0 | Released into the public domain by their makers. `src/resources/starter/starter.json` lists each file's page, author, licence, what was changed (trimmed, faded, re-encoded) and its SHA-256 |

## Libraries compiled into Montage

| Component | Licence | Licence file |
|---|---|---|
| [whisper.cpp and ggml](https://github.com/ggml-org/whisper.cpp) | MIT | the source's `LICENSE` (copied into the packages) |
| [llama.cpp](https://github.com/ggml-org/llama.cpp) (on whisper.cpp's ggml) | MIT | the source's `LICENSE` (copied into the packages) |
| [RNNoise](https://github.com/xiph/rnnoise) and its model | BSD-3-Clause | the source's `COPYING` (copied into the packages) |
| [SQLite](https://www.sqlite.org) 3.50 (with FTS5), for the sound library's index | Public domain | none needed ([sqlite.org/copyright.html](https://www.sqlite.org/copyright.html)) |
| [Lua](https://www.lua.org) 5.4 | MIT | [LICENSES/MIT-Lua.txt](LICENSES/MIT-Lua.txt) |
| [PortAudio](https://www.portaudio.com) 19.7.0 (its ALSA, Core Audio and WASAPI host APIs), for the audio devices | MIT (with non-binding requests) | the source's `LICENSE.txt` (copied into the packages) |
| [libvmx](https://github.com/openmediatransport/libvmx) (commit 31724bb), Open Media Transport's VMX codec, with [sse2neon](https://github.com/DLTcollab/sse2neon) on ARM | MIT, MIT | the source's `LICENSE.txt` (copied into the packages); [LICENSES/MIT-sse2neon.txt](LICENSES/MIT-sse2neon.txt) |
| [libvmaf](https://github.com/Netflix/vmaf) v3.2.1 (commit f85a853), Netflix's VMAF, with its VMAF models compiled in (v0.6.1, v0.6.3, v1.0.16 and its high frame rate models, and its HDR model hdr_vmaf v1.1.8 in its four variants, fetched at build time from the repository at commit 74f930d and checked by SHA-256), and the code it carries: [LIBSVM](https://www.csie.ntu.edu.tw/~cjlin/libsvm/) (Copyright (c) 2000-2019 Chih-Chung Chang and Chih-Jen Lin), Tom Distler's IQA (Copyright (c) 2011, Tom Distler), Xiph.Org's PSNR-HVS (Copyright 2001-2012 Xiph.Org and contributors) and pdjson (public domain). Copyright 2016-2026 Netflix, Inc. Montage builds it with its own CMake (`third_party/libvmaf`: the config.h and version stamp its build generates, and its CPUID queries in C) | BSD-2-Clause-Patent (the models too, in the same repository); BSD-3-Clause, BSD-3-Clause, BSD-2-Clause | the source's `LICENSE` (copied into the packages); [LICENSES/BSD-3-Clause-libsvm.txt](LICENSES/BSD-3-Clause-libsvm.txt), [LICENSES/BSD-3-Clause-IQA.txt](LICENSES/BSD-3-Clause-IQA.txt), [LICENSES/BSD-2-Clause-Xiph-PSNR-HVS.txt](LICENSES/BSD-2-Clause-Xiph-PSNR-HVS.txt) |
| [SVT-JPEG-XS](https://github.com/OpenVisualCloud/SVT-JPEG-XS) v0.10.0 (commit 01bc7cc), the JPEG XS encoder and decoder (Copyright (c) 2024 Intel Corporation), with [cpuinfo](https://github.com/pytorch/cpuinfo) on x86-64 (Copyright (c) 2019 Google LLC, 2017-2018 Facebook Inc., 2012-2017 Georgia Institute of Technology, 2010-2012 Marat Dukhan), built by `scripts/build-svt-jpegxs.sh` | BSD-2-Clause-Patent, BSD-2-Clause | the sources' `LICENSE.md` and `LICENSE` (copied into the packages) |
| [MXL](https://github.com/dmf-mxl/mxl) (the Media eXchange Layer, commit 0d0ece1), with [fmt](https://github.com/fmtlib/fmt) 12.2.0, [spdlog](https://github.com/gabime/spdlog) 1.17.0, [stduuid](https://github.com/mariusbancila/stduuid) 1.2.3 and [picojson](https://github.com/kazuho/picojson) 1.3.0 compiled into it, built by `scripts/build-mxl.sh` (Linux and macOS) | Apache-2.0; MIT, MIT, MIT, BSD-2-Clause | the sources' `LICENSE.txt` and `LICENSE` (in the build's `licenses` folder; the packages do not carry MXL yet) |
| [x265](https://www.x265.org) 4.2, built with its multiview encoder for spatial video (MV-HEVC) export, with one repair (`cmake/PatchX265.cmake`) | GPL-2.0-or-later | the source's `COPYING` (copied into the packages; the release sources carry its tarball) |
| [ThorVG](https://github.com/thorvg/thorvg), with RapidJSON (MIT) and JerryScript (Apache-2.0); its `renderer/tvgInitializer.cpp` is compiled without the program-wide `operator new` and `delete` it ends with | MIT, MIT, Apache-2.0 | the source's licence files (copied into the packages) |
| [OpenEXR](https://github.com/AcademySoftwareFoundation/openexr) 3.5 and [Imath](https://github.com/AcademySoftwareFoundation/Imath), with the [OpenJPH](https://github.com/aous72/OpenJPH) (BSD-2-Clause), [libdeflate](https://github.com/ebiggers/libdeflate) (MIT) and [zstd](https://github.com/facebook/zstd) (BSD-3-Clause) OpenEXR bundles | BSD-3-Clause, BSD-3-Clause, BSD-2-Clause, MIT, BSD-3-Clause | the sources' licence files (copied into the packages) |
| [bmx](https://github.com/ebu/bmx) 1.7, the EBU's MXF library, with its [libMXF and libMXF++](https://github.com/ebu/bmx/tree/main/deps) and [uriparser](https://github.com/uriparser/uriparser) 1.0, and the version stamp each compiles in from [cmake-git-version-tracking](https://github.com/andrew-hardin/cmake-git-version-tracking); bmx's JPEG XS parser is changed at configure time to take codestreams of four components (alpha) as well as three, and libMXF's array and Avid index table reading and bmx's essence reader and edit rate conversion to bear damaged files (each change marked "Montage:") | BSD-3-Clause (uriparser's library: BSD-3-Clause; cmake-git-version-tracking: MIT) | the sources' licence files (copied into the packages) |
| [c2pa-rs](https://github.com/contentauth/c2pa-rs) (`c2pa-c-ffi`) and the Rust crates it uses | MIT or Apache-2.0; each crate's own | `c2pa` in the packages' `licenses` folder, one folder per crate |
| The ASC's [FDL library](https://github.com/ascmitc/fdl) 1.0.2 (`libfdl_core`, with the FDL JSON schemas), which reads, checks and transforms Framing Decision Lists, and [jsoncons](https://github.com/danielaparker/jsoncons) 1.5.0, its JSON parser and schema validator. Copyright 2024-present American Society Of Cinematographers; Copyright (c) 2013-2020 Daniel Parker | Apache-2.0, BSL-1.0 | the sources' licence files and the FDL library's `NOTICE` (copied into the packages); [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt) |
| [libdatachannel](https://github.com/paullouisageneau/libdatachannel) 0.24.6 (WebRTC for live review in a browser), with [libjuice](https://github.com/paullouisageneau/libjuice) (ICE), [usrsctp](https://github.com/sctplab/usrsctp) (data channels), [libSRTP](https://github.com/cisco/libsrtp) (media encryption), [Plog](https://github.com/SergiusTheBest/plog) (logging) and [JSON for Modern C++](https://github.com/nlohmann/json). Copyright (c) Paul-Louis Ageneau and contributors; Copyright (c) 2015 Randall Stewart and Michael Tuexen; Copyright (c) 2001-2017 Cisco Systems, Inc.; Copyright (c) 2022 Sergey Podobry; Copyright (c) 2013-2025 Niels Lohmann | MPL-2.0, MPL-2.0, BSD-3-Clause, BSD-3-Clause, MIT, MIT | the sources' licence files (copied into the packages). The MPL-2.0 files are unchanged; their source is at the links here |
| [picoquic](https://github.com/private-octopus/picoquic) 2026.11.30 (QUIC, for Media over QUIC review streams and capture), with [picotls](https://github.com/h2o/picotls) (TLS 1.3) and its minimal crypto library's [micro-ecc](https://github.com/kmackay/micro-ecc) and [cifra](https://github.com/ctz/cifra); fetched when Montage is configured, not on Windows yet. Copyright (c) 2017 Private Octopus; Copyright (c) 2016 DeNA Co., Ltd., Kazuho Oku; Copyright (c) 2014 Kenneth MacKay; cifra by Joseph Birr-Pixton | MIT, MIT, BSD-2-Clause, CC0-1.0 | the sources' licence files |
| [VST 3 SDK](https://github.com/steinbergmedia/vst3sdk) (interfaces and host helpers) | MIT | [third_party/vst3sdk/LICENSE.txt](third_party/vst3sdk/LICENSE.txt) |
| [cgltf](https://github.com/jkuhlmann/cgltf) 1.14, which reads glTF 2.0 models, with one change: numbers of more than a byte are read from any address (marked "Montage:") | MIT | [third_party/cgltf/LICENSE](third_party/cgltf/LICENSE) |
| [tinyobjloader](https://github.com/tinyobjloader/tinyobjloader) 2.0.0rc13, which reads OBJ models, with two changes: its exponent's overflow check leaves room for the digit it adds, and a joint's number past an integer is refused as a negative one is (marked "Montage:") | MIT (its optional earcut triangulator, ISC, is not compiled in) | [third_party/tinyobjloader/LICENSE](third_party/tinyobjloader/LICENSE) |
| [CLAP](https://github.com/free-audio/clap) headers | MIT | [third_party/clap/LICENSE](third_party/clap/LICENSE) |
| Celemony's [ARA Audio Random Access SDK](https://github.com/Celemony/ARA_SDK) 2.3.0: the API headers (with the VST3 and CLAP companion headers) and the ARA Library's host dispatch, for hosting ARA plug-ins. ARA Audio Random Access is a trademark of Celemony Software GmbH | Apache-2.0 | [third_party/ara/LICENSE.txt](third_party/ara/LICENSE.txt) |
| [OpenFX](https://github.com/AcademySoftwareFoundation/openfx) headers | BSD-3-Clause | [third_party/openfx/LICENSE](third_party/openfx/LICENSE) |
| Blackmagic DeckLink SDK 12.0 headers (Linux and macOS as Blackmagic wrote them; Windows' written from them by `scripts/decklink-win-headers.py`) | Blackmagic Design's header licence | [third_party/decklink/LICENSE](third_party/decklink/LICENSE) |
| NDI SDK 6 headers | MIT (these files only) | [third_party/ndi/LICENSE](third_party/ndi/LICENSE) |
| [wayland-protocols](https://gitlab.freedesktop.org/wayland/wayland-protocols)' color-management-v1 (1.41 or later; CI uses 1.46), compiled in as the client code wayland-scanner generates from it (Copyright 2019 Sebastian Wick, 2019 Erwin Burema, 2020 AMD, 2020-2024 Collabora, Ltd., 2024 Xaver Hugl, 2022-2025 Red Hat, Inc.), and [libwayland-client](https://gitlab.freedesktop.org/wayland/wayland) (Copyright © 2008-2012 Kristian Høgsberg, 2010-2012 Intel Corporation, 2011 Benjamin Franzke, 2012 Collabora, Ltd.), linked from the system: the HDR viewer on Linux (`src/app/WaylandColor.cpp`), where both are found | MIT, MIT | the copyright and permission notice in the protocol's XML; the source's `COPYING` |

## Libraries bundled in the packages

The packages bundle these shared libraries and their dependencies. Each package's `licenses/BUNDLED.txt` lists every
one with its exact version, licence and source.

- [FFmpeg](https://ffmpeg.org), built by `scripts/build-ffmpeg.sh` with `--enable-gpl` (and never `--enable-nonfree`),
  which makes this build GPL-2.0-or-later; with [x264](https://www.videolan.org/developers/x264.html) (GPL-2.0-or-later),
  [x265](https://www.x265.org) 4.2 (GPL-2.0-or-later; linked into libavcodec with one repair,
  `cmake/PatchX265.cmake`: its `COPYING` is copied into the packages' `ffmpeg` licences folder and its source is among
  the release's sources), libvpx (BSD-3-Clause), SVT-AV1 (BSD-3-Clause-Clear), dav1d
  (BSD-2-Clause), Opus (BSD-3-Clause), OpenJPEG (BSD-2-Clause), [SRT](https://github.com/Haivision/srt) (MPL-2.0;
  in the Windows package version 1.5.7 with one change, linked into libavformat: its `LICENSE` is copied into the
  package's `ffmpeg` licences folder, the change is in `scripts/build-ffmpeg.sh`, and the source as built is among the
  release's sources), librist (BSD-2-Clause),
  [GnuTLS](https://gnutls.org) (LGPL-2.1-or-later, with Nettle and GMP under LGPL-3.0-or-later or GPL-2.0-or-later;
  FFmpeg's HTTPS and the DTLS of its WHIP sender) and
  [OpenAPV](https://github.com/AcademySoftwareFoundation/openapv) 0.2.1.3 (BSD-3-Clause, Copyright (c) 2022 Samsung
  Electronics Co., Ltd.; linked into libavcodec for APV encoding, its `LICENSE` copied into the packages' `ffmpeg`
  licences folder) and [VVenC](https://github.com/fraunhoferhhi/vvenc) 1.14.0 (BSD-3-Clause-Clear, Copyright (c)
  2019-2026 Fraunhofer-Gesellschaft zur Förderung der angewandten Forschung e.V. & The VVenC Authors; linked into
  libavcodec for VVC encoding, with the code it carries: parts of the VVC reference software VTM (BSD-3-Clause,
  Copyright (c) 2010-2023 ITU/ISO/IEC), [nlohmann/json](https://github.com/nlohmann/json) (MIT, Copyright (c)
  2013-2022 Niels Lohmann) and [SIMDe](https://github.com/simd-everywhere/simde) (MIT, Copyright (c) 2017 Evan
  Nemerson); their licences copied into the same folder as `VVenC-*.txt`).
- [Qt](https://www.qt.io) 6 (LGPL-3.0): Core, Gui, Widgets, Network, Concurrent, Xml and Multimedia. You may replace
  the bundled Qt libraries with your own build of the same version. And Qt Shader Tools (GPL-3.0), which compiles
  OpenColorIO's shaders for the GPU while Montage runs, with the [glslang](https://github.com/KhronosGroup/glslang)
  (BSD-3-Clause and others, listed in its licence file) and [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross)
  (Apache-2.0) it includes.
- [OpenColorIO](https://opencolorio.org) (BSD-3-Clause), [ONNX Runtime](https://onnxruntime.ai) (MIT, with its own
  third-party notices), [LibRaw](https://www.libraw.org) (LGPL-2.1 or CDDL-1.0), [lilv](https://drobilla.net/software/lilv)
  (ISC), [libmysofa](https://github.com/hoene/libmysofa) (BSD-3-Clause), [OpenJPEG](https://www.openjpeg.org)
  (BSD-2-Clause), [libjxl](https://github.com/libjxl/libjxl) (BSD-3-Clause, with the royalty-free patent grant in its
  `PATENTS` file; JPEG XL in and out) with Highway (Apache-2.0 or BSD-3-Clause), Brotli (MIT) and Little CMS (MIT; also used directly, to convert
  JPEG XL colour profiles), and [OpenSSL](https://www.openssl.org) 3 (Apache-2.0; encrypted DCPs, signatures and KDMs).
- The Linux AppImage starts with the AppImage project's [type2-runtime](https://github.com/AppImage/type2-runtime)
  20251108 (MIT, Copyright (c) 2004-23 probonopd), linked with [libfuse](https://github.com/libfuse/libfuse) 3.15.0
  (LGPL-2.1, with the runtime's change to it), [squashfuse](https://github.com/vasi/squashfuse) 0.5.2 (BSD-2-Clause,
  Copyright (c) 2012 Dave Vasilevsky and Phillip Lougher), [Zstandard](https://github.com/facebook/zstd) (BSD-3-Clause),
  [zlib](https://zlib.net) (Zlib), [mimalloc](https://github.com/microsoft/mimalloc) (MIT) and
  [musl](https://musl.libc.org) (MIT). Their licences are in `packaging/linux/appimage-runtime`. The runtime's source has
  its change to libfuse and the scripts that build it, so you may link it with your own libfuse.

## Not included

Montage does not include the Blackmagic Desktop Video driver, the NDI Runtime or the Blackmagic RAW SDK; it uses them
when they are installed. NDI® is a registered trademark of Vizrt NDI AB ([ndi.video](https://ndi.video)). VST® is a
registered trademark of Steinberg Media Technologies GmbH.

Nor AV2's libraries, which are optional, not in packages, and flagged: a build configured with `MONTAGE_WITH_AV2` (off
by default; `scripts/build-av2.sh` builds them from pinned tags) links VideoLAN's
[dav2d](https://code.videolan.org/videolan/dav2d) 0.0.1 to read AV2 (BSD-2-Clause, as its COPYING states: Copyright ©
2018-2026, VideoLAN and dav2d authors) and the Alliance for Open Media's [AVM](https://github.com/AOMediaCodec/avm)
v1.0.0, AV2's reference software, to write it (BSD-3-Clause-Clear, Copyright (c) 2021, Alliance for Open Media, with
the Alliance for Open Media Patent License 1.0 in its PATENTS file). Both licences are flagged for review, so Montage's
packages are built without AV2; only the Linux CI job builds it, to run its tests.

AI models are not included either: Montage downloads each one when a feature first needs it, and names the model and
its licence when it asks to download it, and checks the licence and every file's SHA-256 before using it. Two are not
under a software licence, so they are downloaded from their authors' pages as they are and never repackaged:

- Bandit v2's weights (dialogue, music and effects; Watcharasupat, Wu and Orife), CC BY-SA 4.0, from the authors'
  Zenodo record 12701995 (https://zenodo.org/records/12701995): one checkpoint for each of English (`checkpoint-eng.ckpt`,
  SHA-256 `3d14c48399ddb42be6fca6c316adc1b7d67d0e648e4e937359811aa6fa8b8cd2`), many languages (`checkpoint-multi.ckpt`,
  `abcfccf65446752a057f4a302c941479a54b7560ebf8d7bca039d2ea98e64cfc`), German (`checkpoint-deu.ckpt`,
  `87ab6c9ec9677ddb7d344a8e3f62f9741837407a679dc8a7c8c0c359dfd05a13`), French (`checkpoint-fra.ckpt`,
  `bd4f998a0ab53f0b2d9fefe020479d31f44acd4ff0ce9a8f5685322add2a09f6`), Spanish (`checkpoint-spa.ckpt`,
  `d45be34bde0a822249a048386b9e4fa6ca3b5b6097c076b4f13afb0e07f777e8`), Mandarin Chinese (`checkpoint-cmn.ckpt`,
  `76487231b14b56f072f16f5e9c4f7d0a3e353f89b8bd86e0bc808ec870a6b6ea`) and Faroese (`checkpoint-fao.ckpt`,
  `46d460eb86b925354e0c5794fdfdc56bc6ec04c1bba20d23715987eb0aff3d63`). Trained on the authors' DnR v3, made from openly
  licensed sources.
- Conv-TasNet's weights for two voices talking over each other (speaker separation), by Joris Cosentino, CC BY-SA 4.0 as
  the repository declares (its model card's notice text says Attribution-ShareAlike 3.0 Unported; both allow use and
  redistribution), from https://huggingface.co/JorisCos/ConvTasNet_Libri2Mix_sepclean_16k at commit
  `e1ef95ab7a037950f3a606b9a56760cf94701d3d` (`pytorch_model.bin`, SHA-256
  `8d97f012f7b2f22bb79cb0d0983a7ba27a52c1796ee3f63cbf25b4d28630adce`). Trained on Libri2Mix's clean two-speaker mixtures,
  whose speech is LibriSpeech's (CC BY 4.0).

Nor gphoto2: File › Tethered Capture runs the [gphoto2](http://www.gphoto.org) program installed on the computer (GPL-2.0-or-later, built on
[libgphoto2](https://github.com/gphoto/libgphoto2), LGPL-2.1-or-later), or one the user names, as a separate program;
Montage links nothing of it and its packages do not carry it. Its test runs a stand-in of Montage's own
(`tests/tools/gphoto2_standin.cpp`) in its place.

The streaming package test plays packages with [hls.js](https://github.com/video-dev/hls.js) (Apache-2.0) and
[dash.js](https://github.com/Dash-Industry-Forum/dash.js) (BSD-3-Clause), fetched from npm when the build is configured
(`MONTAGE_TEST_STREAMING_PLAYERS`); neither is part of Montage or its packages.

The tests also build libvmaf's own `vmaf` program from the same sources (`montage_test_vmaf`), to check Montage's VMAF
scores against it; it is not part of Montage or its packages.

The 3D compositing test reads Montage's USD exports back with [tinyusdz](https://github.com/lighttransport/tinyusdz)
(Apache-2.0, Copyright (c) 2020-2023 Syoyo Fujita), which only the Linux CI job builds, at a pinned commit, with
`scripts/build-tinyusdz.sh`, into a small reader of Montage's own (`tests/tools/usd_readback.cc`); it is not part of
Montage or its packages.

The HDR viewer's Linux test runs it under [Weston](https://gitlab.freedesktop.org/wayland/weston) 16.0.2 (MIT,
Copyright © 2008-2012 Kristian Høgsberg, 2010-2012 Intel Corporation and others, as its `COPYING` lists), the Wayland
reference compositor, with its colour management, which only a Linux CI job builds, from pinned tags, with
`scripts/build-weston.sh` (and the libdisplay-info, MIT, its build fetches); it is not part of Montage or its packages.
