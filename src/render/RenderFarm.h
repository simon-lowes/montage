// Montage — remote rendering: a
// render farm is a folder every computer can reach (a network share), or a farm server's job database on the local
// network (render/FarmServer.h; named "montage-farm://KEY@host:port" wherever a farm folder is asked for). The app's Render Queue and `montage-cli farm
// submit` put jobs in it, each the project as it was with the export's settings; `montage-cli node <farm>` on any
// computer with Montage takes the waiting jobs one at a time and renders them, writing where the job says (through its
// own path mapping, for media mounted elsewhere), and anyone can follow, cancel, retry or remove them.
//
// The folder: jobs/<id>/job.json (name, sequence, settings, stems, who sent it) and project.json (the project, its
// paths absolute); a node claims a job by creating jobs/<id>/claim (only one creation can succeed) and writes
// status.json (state, progress, a heartbeat count) as it renders; a cancel file asks it to stop. nodes/<name>.json is
// each node's heartbeat. Nothing relies on the computers' clocks agreeing: a node that stops answering is noticed by
// its heartbeat count not changing for a minute of the watcher's own time, and its job is taken back for another. (A
// heartbeat seen for the first time is judged by how long before the watcher's own its file was written, both
// stamped by the share; only where the share keeps each writer's own times do the clocks need to agree within that
// minute.)
// (Jobs are taken oldest first by the sending computer's clock, which only orders them.)
//
// A job sent in segments (render/SegmentedExport.h) is a job for each segment, rendered by whichever nodes are free,
// and a join job that waits for them all: the node that takes it checks each segment (its frames and the hash its node
// wrote), renders the sound once and joins the segments into the output. A segment that fails is tried again (twice)
// on its own, and one that does not check out at the join is rendered again alone. IMF and DCP packages are sent in
// segments the same way, the segments coding pictures and the join wrapping them.
//
// Each job says what it needs of its node (FarmNeeds: its encoder, the memory it is estimated to take, the GPU), and
// each node what it takes (FarmLimits, in its heartbeat): a node leaves a job beyond its limits for one that may take
// it, and the queue says when no node answering may. Whoever the farm and a job name (web addresses, FarmNotify) are
// told once when a job is done or fails, and when it stalls: its node stops answering (its job handed back), or its
// progress stands still for the farm's stall time. A node is told once by marking the job (a file only one creation of
// succeeds), so however many nodes and servers watch, each ending and each stall is sent once.
#pragma once

#include <QJsonObject>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/Model.h"
#include "render/Exporter.h"

namespace montage {

struct ImfSettings;
struct DcpSettings;

struct FarmJob;

// What a job needs of the node that renders it (job.json "needs"), worked out when it is sent.
struct FarmNeeds {
    std::string codec;    // its video encoder as the export names it ("libx264", "prores_ks", "hw_h264"; "jpeg2000" for
                          // an IMF or DCP package's pictures; "" none)
    double memoryGb = 0;  // the memory it is estimated to take (or what the sender said)
    bool gpu = false;     // its frames are drawn on the GPU (ExportSettings::gpu), or the sender asked for a GPU
    int projectLevel = 0; // the level of its project (core/ProjectCompat.h; 0: sent before jobs said)
};
// What a node takes (FarmNodeOptions::limits, said in its heartbeat).
struct FarmLimits {
    std::vector<std::string> codecs;  // only jobs coded with these (empty: any)
    double memoryGb = 0;              // jobs needing at most this much (0: this computer's memory)
    bool gpu = true;                  // false: its GPU is kept for other work (no GPU jobs; hardware families coded in software)
    // The highest project level it reads (0: a node from before nodes said). A project of a higher one holds what this
    // node's Montage would leave out of the render, so it is left for a node that knows it.
    int projectLevel = 0;
};
// Whether a node with `limits` may take a job needing `needs`; `why` says what it lacks.
bool farmNodeMayTake(const FarmLimits& limits, const FarmNeeds& needs, std::string* why = nullptr);
std::string farmLimitsText(const FarmLimits& limits);  // "any codec, 31.2 GB, GPU"
double farmMemoryGb();  // this computer's memory, GB (0 when unknown)

// What a sender adds to a job.
struct FarmJobExtras {
    double memoryGb = 0;  // what it needs (0: estimated from the picture and the codec)
    bool gpu = false;     // only a node with a GPU may take it
    std::vector<std::string> notify;  // web addresses told when it ends or stalls (with the farm's own)
};
// A job's needs as they are estimated: frames of the export's coded size in flight through decoding, compositing and
// the encoder's look-ahead, plus the program itself.
FarmNeeds farmJobNeeds(const Sequence& seq, const ExportSettings& settings, const FarmJobExtras* extras = nullptr);
FarmNeeds farmPackageNeeds(const Sequence& seq, const FarmJobExtras* extras = nullptr);

// Whom the farm tells (farm.json): web addresses sent a JSON object (event "done", "failed" or "stalled", the job's id,
// name, output, node, error or reason, who noticed and when) by HTTP POST, and how long a render's progress may stand
// still before it is told as stalled.
struct FarmNotify {
    std::vector<std::string> urls;
    int stallSeconds = 15 * 60;  // 0: never
};
FarmNotify farmNotifySettings(const std::string& farm);
bool setFarmNotifySettings(const std::string& farm, const FarmNotify& notify, std::string* error = nullptr);
// How long one notification may take in all, ms (10 s unless set): an address that answers slowly, or trickles its
// answer, holds up the farm's watcher and nodes no longer than that (each send is tried three times).
void setFarmNotifyTimeout(int ms);
int farmNotifyTimeout();
// Tells the farm's and the job's addresses of `event` for job `j` once: whoever marks the job first sends it ("stalled"
// once for each claim, the others once for each run). False when it was told already or no one is to be told.
bool notifyFarmJob(const std::string& farm, const FarmJob& j, const std::string& event, const std::string& detail, const std::string& by);

// An export's settings as JSON and back (every field; what is missing keeps its default). False with `error` when a
// value has the wrong type.
QJsonObject exportSettingsToJson(const ExportSettings& s);
bool exportSettingsFromJson(const QJsonObject& o, ExportSettings& s, std::string* error = nullptr);

// One render as the queue and the farm's nodes make it: the export, then its stems (StemGroups, 0 none) in the second
// half of the progress. `keptUnsigned` as exportSequence's (the export kept though it failed, its stems not made).
bool renderExport(const Project& p, Id sequence, const ExportSettings& s, int stems, const ExportProgress& progress,
                  const std::atomic<bool>* cancel, std::string* error, std::string* encoder = nullptr,
                  bool* keptUnsigned = nullptr);

// Path mapping: a path starting with `from` (a folder; "\" and "/" alike, letters' case kept) is given `to` in its
// place, its separators made `to`'s. The first map that fits is used.
struct FarmPathMap {
    std::string from, to;
};
std::string mapFarmPath(const std::string& path, const std::vector<FarmPathMap>& maps);
// "from=to" (the last "=" splits, so a Windows path's own are kept); false when it is not that.
bool parseFarmPathMap(const std::string& text, FarmPathMap& map);

enum class FarmState { Waiting, Rendering, Done, Failed, Cancelled };
const char* farmStateName(FarmState s);  // "waiting", "rendering", ...

struct FarmJob {
    std::string id;  // sortable by when it was sent: yyyyMMdd-HHmmsszzz-xxxxxx
    std::string name, output, submittedBy, submitted;  // submitted: ISO 8601, the sender's clock
    FarmState state = FarmState::Waiting;
    double progress = 0;
    std::string node;   // who renders or rendered it
    std::string error;  // a failure's
    std::string encoder;
    std::string started, finished;  // ISO 8601, the node's clock
    int64_t beat = 0;   // the node's heartbeat count while rendering
    bool cancelRequested = false;  // asked to stop, not stopped yet
    std::string claim;  // who holds it (a node's token for this run), while claimed
    // A job sent in segments: a segment's join job (`group`) and its number (1 based) of `segments`; the join itself has
    // `join` and the number of its segments.
    std::string group;
    int segment = 0, segments = 0;
    bool join = false;
    // Two passes across segments: 1 = a segment's first pass (measuring), 2 = its second (waiting for every first).
    int pass = 0;
    // An encrypted DCP's segments and join: the thumbprint of the leaf certificate its codestreams are sealed for (the
    // signer's), which only a node holding that chain joins.
    std::string signer;
    FarmNeeds needs;
};
struct FarmNodeInfo {
    std::string name, host, state;  // state: idle, rendering, stopped
    std::string job;                // being rendered
    std::string updated;            // ISO 8601, the node's clock
    int64_t beat = 0;
    // The encoder it codes each hardware family with ("h264" -> "h264_nvenc"; "libx264" when it has none for it).
    std::map<std::string, std::string> encoders;
    std::string signer;  // the thumbprint of the DCP signing chain's leaf it joins encrypted DCPs with ("" none)
    FarmLimits limits;
    // When its file was last written, ms since 1970 by the clock that stamps the share's files (the file server's, or
    // the writer's where the share keeps theirs); compared only with another file's on the share (FarmHeartbeats).
    int64_t written = 0;
};

// The farm's folders made when missing; false with `error` when it cannot be used.
bool openFarm(const std::string& farm, std::string* error = nullptr);
// Sends a job: `project` as it is now, its sequence `sequence` exported with `settings` (its path where the nodes
// write, before their mapping). `id` gets the job's. With `segments` > 1, split into that many (at cuts near equal
// lengths; fewer for a short range) and a join job, whose id `id` gets; refused when the export cannot be split
// (exportSplits). The segments' files go in a hidden folder beside the output, removed once joined. Two passes
// (`twoPass`) send each segment's first pass as a job of its own; the second passes wait for all of them, and each
// takes its share of the bits by what its first pass measured (twoPassBitrates).
bool submitFarmJob(const std::string& farm, const std::string& name, const Project& project, Id sequence, const ExportSettings& settings,
                   int stems, std::string* id = nullptr, std::string* error = nullptr, int segments = 1, const FarmJobExtras* extras = nullptr);
// A mastering package (render/Imf.h Application #2E, render/Dcp.h) sent in `segments`: each segment's node codes its
// share of the pictures as JPEG 2000 codestreams into a hidden folder beside `parent` (where the package's folder is
// made, before the nodes' mapping), and the join's checks them, makes the sound and everything else and wraps them as
// they are (the picture track file as one node would have made it). `id` gets the join's. Refused for what cannot be
// made in segments (Application #5, supplemental packages, an encrypted DCP without a folder for its DKDM). An
// encrypted DCP's codestreams are sealed for the sender's signing leaf (DcpSettings::certificates), and only a node
// holding that chain in its own certificates folder joins it (FarmNodeOptions::certificates): its segments are coded
// only while such a node answers, so none is coded for a join no node can make. A chain on the farm's share or in
// `parent` is refused, as every node could read its key.
bool submitFarmImf(const std::string& farm, const std::string& name, const Project& project, Id sequence, const ImfSettings& settings,
                   const std::string& parent, int segments, std::string* id = nullptr, std::string* error = nullptr,
                   const FarmJobExtras* extras = nullptr);
bool submitFarmDcp(const std::string& farm, const std::string& name, const Project& project, Id sequence, const DcpSettings& settings,
                   const std::string& parent, int segments, std::string* id = nullptr, std::string* error = nullptr,
                   const FarmJobExtras* extras = nullptr);

// A package's settings as jobs keep them (the farm's, and the app's background jobs): every field, as JSON.
QJsonObject imfSettingsToJson(const ImfSettings& s);
bool imfSettingsFromJson(const QJsonObject& o, ImfSettings& s, std::string* error = nullptr);
QJsonObject dcpSettingsToJson(const DcpSettings& s);
bool dcpSettingsFromJson(const QJsonObject& o, DcpSettings& s, std::string* error = nullptr);

std::vector<FarmJob> farmJobs(const std::string& farm);  // oldest first
std::vector<FarmNodeInfo> farmNodes(const std::string& farm);
// The nodes heard from lately: not stopped, their heartbeat written within `staleMs` by the clock that stamps the farm's
// files (a server's, or a share's, read from a file written there now).
std::vector<FarmNodeInfo> farmNodesAnswering(const std::string& farm, int64_t staleMs = 60000);
// Why a waiting job waits on: "" when one of `answering` (the nodes heard from: running, their heartbeat moving) may
// take it or none answers, else what none of them has ("no node answering may take it: it needs 24 GB of memory").
std::string farmJobBlocked(const FarmJob& job, const std::vector<FarmNodeInfo>& answering);
// A waiting job is cancelled at once; a rendering one is asked to stop (its node looks every half second; a share's
// caching can delay its seeing the request). A join job's segments that have not ended are cancelled with it.
bool cancelFarmJob(const std::string& farm, const std::string& id, std::string* error = nullptr);
// A failed or cancelled job (or one a stopped node left) waits again; a join job's failed and cancelled segments too.
bool retryFarmJob(const std::string& farm, const std::string& id, std::string* error = nullptr);
// A job that is not rendering, with its copy of the project; the output stays. A join job's segments go with it (none
// may be rendering), and their files when the folder is reachable from here.
bool removeFarmJob(const std::string& farm, const std::string& id, std::string* error = nullptr);

// Notices heartbeats that stop: `stale` is true once the same beat has been seen for `ms` of this computer's time. A
// beat seen for the first time counts from `age` ms before (how long before this node's own heartbeat its file was
// written, by the share's clock: FarmNodeInfo::written), so a node that has only just started (`once`, run now and
// then) sees one that stopped long ago as stopped, not as answering until it has watched it a minute itself.
class FarmHeartbeats {
public:
    explicit FarmHeartbeats(int64_t ms = 60000) : ms_(ms) {}
    bool stale(const std::string& key, int64_t beat, int64_t age = 0);
    void forget(const std::string& key) { seen_.erase(key); }
    // `ms` that did not count (the farm could not be reached, so no heartbeat could be written or read): every beat
    // watched is judged as if seen that much later.
    void pause(int64_t ms);

private:
    struct Seen {
        int64_t beat = -1;
        int64_t since = 0;
    };
    int64_t ms_;
    std::map<std::string, Seen> seen_;
};

// A job taken back from a node that stopped answering, to wait for another: only while `claim` (FarmJob::claim, as
// seen when it was judged silent) still holds it, and only one watcher's taking succeeds.
bool reclaimFarmJob(const std::string& farm, const std::string& id, const std::string& claim, std::string* error = nullptr);

// Watching a farm's rendering jobs, as every node does between jobs and a farm server does all the time: a job whose
// heartbeat stands still for `staleMs` is handed back for another node and told as stalled, and one whose progress
// stands still for the farm's stall time is told as stalled (each once, whoever watches).
struct FarmWatchOptions {
    std::string farm;
    int64_t staleMs = 60000;
    std::string by;  // who watches ("node A", "the farm server")
    std::function<void(const std::string&)> log;
};
class FarmWatcher {
public:
    explicit FarmWatcher(const FarmWatchOptions& options);
    // One look. `ageOf` gives how long ago a file stamped `written` (by the share's or server's clock) was written, for
    // a heartbeat seen for the first time (FarmHeartbeats); without it a server's clock is asked, and a folder's
    // heartbeats count from now. A file is never judged older than the server's last start. While the farm cannot be
    // reached nothing is judged, and that time does not count once it is back: an outage alone takes no job back.
    // Returns how long (ms) the farm had been out of reach when it is found back, else 0.
    int64_t look(const std::function<int64_t(int64_t written)>& ageOf = {});

private:
    FarmWatchOptions o_;
    FarmHeartbeats beats_;
    int64_t lastLook_ = 0;  // when the farm was last looked at whole (this computer's clock)
    int64_t lostAt_ = 0;    // the last whole look before the farm could not be reached (0 while it can)
    struct Still {
        double progress = -1;
        int64_t since = 0;
    };
    std::map<std::string, Still> still_;
};

struct FarmNodeOptions {
    std::string farm;
    std::string name;  // "" = this computer's name
    std::vector<FarmPathMap> maps;
    bool once = false;      // ends when no job is waiting
    int pollMs = 2000;      // between looks for work
    int64_t staleMs = 60000;  // a node silent this long has its job taken back
    std::function<bool()> stopped;  // asked often: true ends the node (its job, half done, waits for another)
    std::function<void(const std::string&)> log;
    // The encoder this node says it codes each hardware family with ("h264", "hevc"); a family left out is what its
    // exports pick (exportHwEncoder), the same choice its routing makes (render nodes compare them: one export's
    // hardware-encoded segments all go to nodes of the same kind). A family given here is only what it says (tests).
    std::map<std::string, std::string> encoders;
    // The DCP signing chain this node joins encrypted DCPs with, never made by the node ("" = its own data folder's,
    // dcp::signerFolder()): it takes such a join only when that chain's leaf is the one the codestreams were sealed for
    // (and the chain whole, its key the leaf's: a chain that cannot be used is said once in the log). A folder in the
    // farm's (however it is reached: through links, or the same folder by another path) is refused when the node
    // starts, and one where the package goes fails its join, as anyone reading it there would hold the key.
    std::string certificates;
    FarmLimits limits;  // what it takes
    // The folders this node writes in, as it names them (after its maps): a job whose output, first-pass statistics,
    // package pictures or keys would go anywhere else (through links too) fails on it, saying where and why, so no one
    // sending jobs can make the node write over its own or anyone's files. Empty: wherever its jobs say (said once when
    // it starts); a node installed as a service always names them.
    std::vector<std::string> outputs;
};
// Runs a render node until stopped (or, `once`, out of work): the oldest waiting job claimed (a segment coded by a
// hardware encoder only when the first of its export's segments to be taken went to a node with the same encoder), its project read with
// the maps applied to every path in it and to the output, rendered with status and heartbeats every half second, then
// done, failed or cancelled. The render goes to a folder of the claim's own beside the output and is moved into place
// only while the node still holds the job. False with `error` only when the farm cannot be used. `rendered` counts the
// jobs it ended (done, failed or cancelled).
bool runFarmNode(const FarmNodeOptions& options, int* rendered = nullptr, std::string* error = nullptr);

}  // namespace montage
