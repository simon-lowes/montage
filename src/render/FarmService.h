// Montage — render nodes and farm servers as services: started with the computer (or the user's session), started
// again whenever they stop, and stopped gently (a node gives its job back for another). `montage-cli node ...
// --install-service` and `montage-cli farm-server ... --install-service` write and start a systemd unit (Linux), a
// launchd job (macOS) or a Windows service, running montage-cli with the same options. A farm server's key never goes
// in the command line where every user can read it: it is kept in an environment file (systemd) or the job's own
// definition (launchd), each readable by its owner only (MONTAGE_FARM_KEY).
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace montage {

struct FarmService {
    std::string name;  // "montage-node", "montage-farm-server"
    std::string description;
    std::string program;                 // montage-cli's own path
    std::vector<std::string> arguments;  // its command and options ("node", the farm, "--name", ...)
    bool system = false;                 // for the whole computer at start-up (administrator), not this user's sessions
};

// What is written for this system, where (`where`), and with which other file (`environment`, `environmentWhere`: the
// key, for systemd; empty without one).
struct FarmServiceFiles {
    std::string definition, where;
    std::string environment, environmentWhere;
};
FarmServiceFiles farmServiceFiles(const FarmService& service);
// Written and started (systemctl, launchctl, the service manager); false with `error`, which says what to run by hand
// when the system's own tool failed. `said`: what was done, and what else may be wanted (a user's systemd services
// starting before anyone logs in).
bool installFarmService(const FarmService& service, std::string* error = nullptr, std::string* said = nullptr);
bool removeFarmService(const std::string& name, bool system, std::string* error = nullptr);

// Windows: runs `body` as the service `name` under the service manager, its stop request (or the computer shutting
// down) making `stopped` true; false when this process was not started by the service manager. Elsewhere false.
bool runAsWindowsService(const std::string& name, const std::function<int(const std::function<bool()>& stopped)>& body, int* exitCode);

}  // namespace montage
