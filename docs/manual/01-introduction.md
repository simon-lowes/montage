# Welcome to Montage

Montage is a video editor for the whole of a project: logging and cutting, colour, sound, captions and delivery. This
manual describes each part of the window and what it is for. It is built into Montage and needs no network.

- **Help › Manual** opens it at the start; type in its search field to find every page that mentions the words.
- **Help › Manual for This Panel** (Shift+F1) opens it at the section about the panel you are working in.
- **Help › Release Notes** and **Help › Known Issues** say what is new in this beta and what it does not do yet.
- **Help › Keyboard Shortcuts** (F1) lists every key, and **Help › Find Command** (Ctrl+Shift+P) finds any command by
  its name.

## The window

The timeline runs along the bottom of the window. Around it sit the panels: each can be moved, put beside or on top of
another, floated in a window of its own or closed, and **Window** opens any panel that is closed. A **workspace** is the
panels laid out for one kind of work (Editing, Colour, Audio, Effects, Captions and Logging, or your own): choose one
from the tabs in the status bar, from **Window › Workspaces**, or with Alt+Shift+1 to 6.

![The Editing workspace: the Source and Program monitors side by side at the top, and beneath them the Media panel with a film’s shots, the timeline with the film cut from them, and the meters.](pictures/window.jpg)

**Simple** mode shows a story row in place of the timeline, for putting a video together in a few steps (see Help ›
Getting Started); **Full** mode shows everything. Either can be chosen the first time Montage starts and changed later.

![Simple mode: the media at the left, the player in the middle, three ideas for the film at the right, and along the bottom the film’s clips as a row of pictures with rows for its titles, music and voice.](pictures/simple.jpg)

## Projects

A project (a `.montage` file) holds its sequences, the media they use (referred to where it is on disk, never copied
unless you ask), bins, grades, captions and settings. **File › Save** keeps it; Montage also keeps unsaved work aside as
you go, and offers it back after a crash. **File › Project History** lists earlier versions of the project to go back
to.

The first time Montage starts, its start window shows where new projects are saved, where it keeps what it can make
again (rendered frames, analyses, proxies) and where downloaded models go: each can be changed there or later in
**Edit › Preferences**.

## Models

Some features use a model that runs on this computer: masks that follow objects, speech to text, finding shots by what
they show, separating stems, translation and more. Montage works without any of them. A feature that needs one says
which, how large it is and its licence, and offers to download it the first time; **Edit › Preferences › Models** lists
them all (the model manager) to download, stop, carry on or remove. A download says how fast it goes and how long is
left. One that stops (Stop, a lost connection, quitting) keeps what came and carries on from there the next time; a disk without room is said before the download begins; every
file is checked against its published checksum before it is used. Offline, the manager says so rather than failing
silently.
