# Delivery and working together

<!-- panels: renderqueue -->
## Render Queue

The **Render Queue** lists the queued exports with their status and progress: Start, Stop, Remove, Retry, Clear
Finished and Show File, and how many render at once. Below it, the render farm: a folder shared with other computers,
where **Send to Farm** puts a job for the render nodes watching that folder. **File › Export** adds a job; presets cover
common deliveries, and an export can be checked against a delivery specification before it starts.

<!-- panels: production -->
## Production

The **Production** panel lists the projects of a production folder on a shared drive, who is editing each, and opens
one to edit or read-only, starts a new one, or brings sequences from one into the project that is open.

<!-- panels: assistant -->
## Assistant

The **Assistant** is a conversation with a language model that edits the open project with Montage's own tools. Each
tool it runs is listed as it goes, every change is an undo step, and Stop drops a request part way. **Plan First** shows
its plan before anything changes, to approve step by step. Its settings choose the service and the model (one on this
computer, or a service you have a key for); nothing is sent anywhere until you choose one.

<!-- panels: scripts -->
## Script Console

The **Script Console** writes, opens, saves and runs Lua or Python scripts on the open project, their output below. A
whole run is one undo step. Scripts kept in the scripts folder are listed under **Tools › Scripts**, and a script can
open a panel of its own beside the console.

## Preferences

**Edit › Preferences** holds every setting, on its page, with its default and a way back to it, what overrides or locks
it, and a search through names and descriptions. The **Models** page also lists every model Montage can download, with
its size, licence and source.
