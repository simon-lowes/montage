// Montage — render nodes and farm servers as services: started with the computer (or the user's session), started
// again whenever they stop, and stopped gently (a node gives its job back for another). `montage-cli node ...
// --install-service` and `montage-cli farm-server ... --install-service` write and start a systemd unit (Linux), a
// launchd job (macOS) or a Windows service, running montage-cli with the same options. A farm server's key never goes
// in the command line where every user can read it: it is kept in an environment file readable by its owner only
// (systemd, MONTAGE_FARM_KEY), or a key file (--key-file) only the user it runs as reads (launchd), or only the system,
// administrators and the service's own account (Windows). Each is made with those permissions, never
// readable by others even for a moment. A render node for the whole computer never runs as the system's all-powerful
// account (root, LocalSystem): it runs as the user who installed it or one named (Linux, macOS), or as its own service
// account (Windows, NT SERVICE\<name>).
#pragma once

#include <QByteArray>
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
    // The account it runs as: "" the system's own for a farm server (and this user's, in this user's sessions); a user's
    // name (Linux, macOS), or "NT SERVICE\<name>", the service's own account (Windows).
    std::string user;
};
// The account a node for the whole computer runs as: `asked`, or when none is named the user who asked for it (through
// sudo, or themselves when not an administrator); on Windows the service's own account. "" with `error` when that
// would be the system's all-powerful account, or none can be told.
std::string farmServiceUser(const std::string& name, const std::string& asked, std::string* error);
// A file made readable and writable by its owner only (`ownerOnly`; else readable by all, written by its owner) from
// the moment it exists: never made with other permissions first and changed after. `replace` replaces one there (it
// is removed first, so its old permissions are not kept); without it a file there is refused. Windows: an access list
// letting in only the system, administrators and the file's owner (and `reader`, an account's SID, to read); elsewhere
// `reader` is a user's name, whose file it is made (an administrator's to do).
bool writePrivateFile(const std::string& path, const QByteArray& data, bool ownerOnly, bool replace, std::string* error = nullptr,
                      const std::string& reader = {});

// What is written for this system, where (`where`), and with which other file (`environment`, `environmentWhere`: the
// key; empty without one).
struct FarmServiceFiles {
    std::string definition, where;
    std::string environment, environmentWhere;
};
FarmServiceFiles farmServiceFiles(const FarmService& service);  // (empty when it cannot be one: validServiceConfig)
bool validServiceConfig(const FarmService& service, std::string* error);
// Written and started (systemctl, launchctl, the service manager); false with `error`, which says what to run by hand
// when the system's own tool failed. `said`: what was done, and what else may be wanted (a user's systemd services
// starting before anyone logs in).
bool installFarmService(const FarmService& service, std::string* error = nullptr, std::string* said = nullptr);
bool removeFarmService(const std::string& name, bool system, std::string* error = nullptr);

// Windows: runs `body` as the service `name` under the service manager, its stop request (or the computer shutting
// down) making `stopped` true; false when this process was not started by the service manager. Elsewhere false.
bool runAsWindowsService(const std::string& name, const std::function<int(const std::function<bool()>& stopped)>& body, int* exitCode);

}  // namespace montage
