# Colour and pictures

<!-- panels: grade -->
## Grade

The **Grade** panel, along the bottom of the Colour workspace, grades the shot at the playhead: lift, gamma and gain
wheels, sliders for exposure, contrast, saturation, temperature and the rest, and curves. Go to another shot and the
panel is that shot's. With several clips selected, a change is made to all of them. The first change adds the effect it
needs, which the Inspector then shows too; double-click a slider or its name to put it back. The buttons beside the
shot's name switch the grade off to compare, set a keyframe and reset it.

![The Colour workspace: a lighthouse in the Program monitor, the scopes measuring it, and along the bottom the Grade panel with its lift, gamma and gain wheels, sliders and curves.](pictures/colour.jpg)

<!-- panels: scopes -->
## Scopes

The **Scopes** panel measures the Program monitor's picture: luma waveform, RGB parade, vectorscope and histogram, one
at a time or all four together, and a chromaticity scope with the Rec.709, P3 and Rec.2020 gamuts drawn on it.

<!-- panels: nodes -->
## Nodes

The **Nodes** panel shows the selected clip's colour grade as nodes: the picture comes in on the left and leaves on
the right, through correctors, parallel and layer mixers, keys, splitters and combiners, compound nodes and mattes.
Click a node to see its controls in the Inspector; drag from an output's dot to an input's to link them. The toolbar
adds nodes after the selected one (Alt+S serial, Alt+P parallel, Alt+L layer), groups nodes into a compound, shares a
node between clips, or flattens the graph back into an effect stack. A colour group's grade before and after the clip's
own is reached from the target above the graph.

<!-- panels: gallery -->
## Gallery

The **Gallery** keeps stills of the Program monitor with their clips' grades, in albums. **Grab Still** takes one at
the playhead, **Wipe** compares the picture with a still, **Split Screen** shows several stills at once, and **Apply
Grade** puts a still's grade on the selected clips. Shared albums are listed in every project.

<!-- panels: clips -->
## Clips

The **Clips** panel shows every picture clip of the sequence in order as a graded thumbnail, numbered, with its
timecode. Click one to go to it. **Lightbox** shows them as a grid to judge a scene's grades together, and **Groups**
shows the colour groups (scenes holding angles holding clips): **Group Shots** makes them for you. A filter narrows the
strip to graded or ungraded clips, a colour label or a group.

<!-- panels: composite -->
## Composite

The **Composite** panel builds the selected clip's picture from a node graph: inputs (the clip, a bin item, another
track, a title, a 3D model or a colour) joined by merges and changed by transform, mask, key, track, effect and grade
nodes. Click a node to see its settings in the Inspector; drag between dots to link nodes; save the graph as a preset
to use on other clips.

<!-- panels: sceneView -->
## 3D Scene

The **3D Scene** panel shows the sequence's 3D scene at the playhead from a free camera: a solved camera's path and
points, 3D layers, models, titles, lights and the scene's camera. Drag to orbit, with the middle button or Alt to pan,
and use the wheel to come nearer; **Frame all** shows everything. Click an item to select its clip and drag it to move
it.
