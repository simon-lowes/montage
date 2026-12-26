# Editing

<!-- panels: timeline -->
## The timeline

The timeline shows the active sequence: video tracks above, audio tracks below, the playhead across them and the
ruler with its markers on top. Drag clips to move them, drag their edges to trim them, and drop media from the Media
panel or the Source monitor onto a track. J, K and L play backwards, stop and play forwards (pressed again, faster);
I and O mark In and Out. The tools in **Sequence** and **Clip** cut, ripple, roll, slip and slide; the Trim mode shows
both sides of an edit. Every change is an undo step (**Edit › Undo**).

![The Trim mode: red brackets on both sides of an edit in the timeline, and the Program monitor showing the last frame before it and the first frame after it side by side.](pictures/trimming.jpg)

Tracks can be locked, hidden, muted or soloed from their headers, and given roles. Caption tracks show their captions
on lanes of their own. Right-click a clip for what can be done to it: speed, transitions, nesting, linking and more.

<!-- panels: source program -->
## Source and Program monitors

The **Source** monitor plays a clip from the Media panel before it is used: mark In and Out, then insert or overwrite
it into the timeline, or drag it there. The **Program** monitor plays the sequence at the playhead. Both have a scrub
bar and transport controls; the Program monitor also shows safe areas, overlays, the master beside a trim target and
comparisons with stills from the Gallery. Double-click a clip in the timeline to open its source in the Source monitor.

The Program monitor plays at the resolution chosen under the picture. **Automatic** lowers it while frames come late and
raises it again when there is time to spare; a paused picture is always whole. **Playback › Show Playback Figures** shows
over the picture how many frames came late or not at all.

<!-- panels: media -->
## Media

The **Media** panel holds the project's media in bins, as thumbnails or as a list with metadata columns. Import files
or folders by dragging them in. Media are logged here: ratings (0 to 5 keys, X rejects), colour labels, keywords and
fields such as scene and take, all searchable. **Smart bins** gather media by rules on those fields. Proxies, relinking
and transcoding are in the panel's context menu.

The first clip put in an empty sequence sets the sequence's size and frame rate, and its colour space when the clip is
HLG or PQ (a colour space you chose for the sequence yourself is kept). Phones and screen recorders do not keep a steady
frame rate: such a clip is marked *variable* in the frame rate column, with its slowest and fastest rate in its tooltip.
Montage shows each of its frames at the time it was recorded, so its sound stays with it.

A project saved by an earlier version looks and sounds as it did. Where that differs from how Montage now reads a
file (a selfie clip that asks to be mirrored, or a recording whose sound has gaps), a message names the clips when the
project opens, and **Interpret Footage** in the bin's context menu switches each to what its file says.

<!-- panels: inspector -->
## Inspector

The **Inspector** shows the selected clip's settings: its position, scale, rotation and opacity, its fixed attributes,
its effects in order and its transitions. Every parameter can be keyframed: click the stopwatch beside it, move the
playhead and change the value. Effects are added from the Effects panel or the Inspector's own menu, reordered by
dragging, switched off or removed.

<!-- panels: effects -->
## Effects

The **Effects** panel lists the video and audio effects, transitions, generators and the audio plug-ins installed on
this computer, in a searchable tree. Drag one onto a clip or an edit point, or select it and press Enter to apply it to
the selected clips.

![The Effects workspace: the Inspector and the Program monitor at the top, the tree of effects beneath at the left, and beside it the timeline with the node graph of the selected clip’s composite under it.](pictures/effects.jpg)

<!-- panels: keyframes -->
## Keyframes

The **Keyframes** panel shows every animated parameter of the selected clip as a row of keyframes over the clip's
length. Drag keys to retime them (selected rows move together), Delete removes them, double-click adds one, and the
context menu sets Linear, Hold, Smooth or Bezier and eases keys in and out. **Graph** shows the values as curves to
shape by their handles.

<!-- panels: index -->
## Sequence Index

The **Sequence Index** lists every clip and marker of the sequence as rows of a table, with colour label, track,
timing, source and effects. Type to filter, click a header to sort, double-click a row to go to it, and edit names in
place.

<!-- panels: stacked -->
## Stacked Timeline

The **Stacked Timeline** shows a second sequence, read-only, so that parts of it can be taken into the active one. Pick
the sequence from its list, select clips or mark a range with I and O, and drag them onto the timeline (Ctrl inserts).
**Swap** makes it the active sequence.

<!-- panels: multicam -->
## Multicam

The **Multicam** panel shows every angle of the multicam clip under the playhead side by side. Click an angle, or
press its number, to switch to it: while the sequence plays this cuts at the playhead, so a scene can be cut live;
stopped, it changes the current shot. **Auto Switch** cuts to whoever is speaking.

<!-- panels: trims -->
## Trims

The **Trims** panel holds the sequence's trim targets: other displays a programme is delivered for (a dimmer screen,
standard dynamic range), each with a trim per shot (lift, gamma, gain, saturation, highlight roll-off). **Analyse
Trims** proposes a starting trim for every shot, **Master Beside** shows the master and the target side by side, and
**Queue Passes** renders every target.
