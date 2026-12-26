# Release notes

## Montage 0.1.0 beta

This is the first beta of Montage: a free (GPL-3.0-or-later) video editor for the whole of a project, from logging and
cutting through colour, sound and captions to delivery. It is for trying out on real work, with the care any beta
needs: keep copies of projects that matter, and report what goes wrong.

### What is in it

- **Editing**: multi-track timeline with ripple, roll, slip and slide, trimming, multicam, nested and stacked
  sequences, a transcript to edit by what is said, and Simple mode for putting a video together in a few steps.
- **Pictures**: keyframed effects and transitions, colour grading with nodes, colour groups, a gallery of stills, HDR
  trims and scopes, compositing, titles and a 3D scene.
- **Sound**: mixer with buses and automation, loudness metering, a sound library, a sampler, ADR recording, and a
  monitoring section for the room.
- **Words**: speech to text, captions in the common formats, translation, a lined script, and finding shots, speech
  and sounds by what they are.
- **Delivery**: exports to the common codecs and packages, a render queue and a render farm on a shared folder, and
  shared production folders.
- **Models** run on this computer and are downloaded only when wanted, each checked before it is used; Edit ›
  Preferences › Models lists them all.

### New in this beta

- A first-run page in the start window: where projects, what Montage can make again and models are kept, each
  changeable there, and the way to the model manager.
- The model manager (Edit › Preferences › Models): every optional model with what it is for, its size, licence and
  source; downloads that stop carry on from where they stopped, and say so plainly when the computer is offline.
- The window fits a laptop's screen in every workspace and language. Controls a panel is too narrow to show are behind
  the » button at the end of its row.
- This manual, built in and searchable, opened at the panel you are in with Help › Manual for This Panel (Shift+F1).
- A Linux package (AppImage) alongside the macOS and Windows ones, with its own FFmpeg built in.
- Help › About Montage names the build: its commit, date, compiler and build type.

### Packages

- **macOS**: a disk image; open it and drag Montage to Applications.
- **Windows**: an installer.
- **Linux**: an AppImage for x86_64 and one for aarch64 (make it executable and run it), and the same files as a
  `.tar.xz` to unpack anywhere. They need glibc 2.39 or later: Ubuntu 24.04, Debian 13, Fedora 40, openSUSE Leap 16
  and newer. Without the `fuse3` package run the AppImage with `--appimage-extract-and-run`: it unpacks itself at each
  start, which takes a little longer.

Each package carries the licences of everything in it, and the source of what it was built from is published beside it.

### Reporting a problem

Report problems, with the steps that cause them, at github.com/simon-lowes/montage/issues. Help › About Montage names
the build to quote. Help › Known Issues lists what this beta does not do yet.
