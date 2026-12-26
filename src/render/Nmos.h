// Montage — an AMWA NMOS Node for the ST 2110 reference output (render/St2110.h) and for receiving ST 2110
// (render/St2110Receive.h), so a facility's broadcast controller finds and routes it as it does other IP gear:
//  - IS-04 v1.3: the Node API over HTTP (the node, its device, the video, sound and data sources, flows and senders),
//    registered with the registry found by DNS-SD (unicast DNS: _nmos-register._tcp in the search domain, from a
//    given server or the system's; or multicast DNS on the local network, in the domain "local"; the best priority
//    first, failing over to the next) or named outright, and kept there by a heartbeat. The Node announces itself by
//    multicast DNS-SD (_nmos-node._tcp.local), its resources' versions in its TXT record while no registry has it
//    (peer to peer).
//  - IS-05 v1.1: the Connection API for the three senders: their constraints, staged and active transport parameters
//    (source and destination addresses and ports, on or off), activation at once or scheduled (absolute or relative
//    TAI times), bulk changes, and the SDP transport file each sends. A sender sending on two paths (ST 2022-7) offers
//    both as its two legs, each turned on and off, and routed, by itself.
//  - Receivers (video, audio and ancillary data), each with two legs for ST 2022-7: staged from a sender's SDP
//    transport file or by their parameters (the multicast group, the source to take, the interface and port), and
//    connected in IS-04 too by a PUT of a sender to their target (its manifest fetched).
// Activating changes the sender (`onActivated`) or what is received (`onReceiverActivated`); the resources' versions
// change with it, and the registry is told.
#pragma once

#include <QByteArrayList>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUuid>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "render/St2110.h"
#include "render/St2110Receive.h"

class QTcpServer;
class QTcpSocket;
class QThread;
class QTimer;
class QNetworkAccessManager;
class QNetworkReply;

namespace montage::nmos {

// A TAI time as NMOS writes it: "<seconds>:<nanoseconds>".
QString taiText(int64_t ns);
bool parseTai(const QString& text, int64_t& ns);

// Whether a page a browser shows from `origin` ("http://host[:port]", as its Origin header has it) is one of the local
// network's: from a private, link-local or loopback address, "localhost" or a name in .local (multicast DNS, which
// leaves no network), or a name without dots or in `domain` (the search domain) all of whose `addresses` are on the
// local network (onLocalNetwork). A routing controller's page is; one on the internet is not. The name alone is not
// enough: an organisation's search domain is often its public one, with pages by many hands on its web servers, which a
// name without dots reaches too.
bool localNetworkOrigin(const QByteArray& origin, const QString& domain, const QList<QHostAddress>& addresses = {});
// The host whose addresses that needs ("" when the origin is judged without: an address, .local, or refused anyway).
QString originNameToLookUp(const QByteArray& origin, const QString& domain);
// An address of the local network: private, link-local or loopback, or on a subnet this computer is on itself (a
// facility that numbers its machines from its public range), or a neighbour's on a virtual private network that numbers
// its machines from 100.64.0.0/10, where this computer has such an address, alone (/32), on an interface of its own.
struct OwnSubnet {
    QHostAddress address;
    int bits = 0;
    bool dialled = false;  // (a provider's line, whose 100.64 addresses are strangers')
};
bool onLocalNetwork(const QHostAddress& a);
bool onLocalNetwork(const QHostAddress& a, const std::vector<OwnSubnet>& own);
// A controller's page as its address was typed ("https://controller.example:8443/routing") as a browser's Origin header
// names it: scheme, host and port, in lower case, the scheme's own port left out. "" when it is not one whole http or
// https address: a name alone, "null", anything with a wildcard.
QString controllerOrigin(const QString& page);

struct NodeOptions {
    QString label = QStringLiteral("Montage");
    QString hostname;              // "" = this computer's name
    QString address;               // the address the APIs are reached at ("" = the interface's, else the first found)
    int port = 0;                  // the APIs' HTTP port (0: any free)
    // Finding the registry: a given Registration API ("http://host:port"), else DNS-SD in `domain` ("" = the system's
    // search domain) through `dnsServer` ("" = the system's).
    QString registry;
    QString domain;
    QString dnsServer;
    bool discover = true;          // look for a registry at all (else the Node API alone, peer to peer)
    bool announce = true;          // announce the Node by multicast DNS-SD
    int heartbeatMs = 5000;
    bool senders = true;           // offer the reference output's senders
    bool receivers = false;        // offer receivers
    QString interface2;            // the receivers' second leg's interface address ("" = the first's)
    // Controllers' pages that may change connections wherever they are ("https://controller.example:8443"), beside the
    // local network's: one reached over a VPN, or from another subnet with public addresses. Each is that scheme, host
    // and port and no other; one that is not a page's address keeps the APIs from starting.
    QStringList allowedControllers;
};

// What a receiver takes now (its active connection).
struct ReceiverConnection {
    int stream = 0;  // 0 video, 1 audio, 2 data
    bool active = false;
    QString senderId;   // "" when none was named
    QString transportFile;  // the sender's SDP, as staged with it ("" none)
    struct Leg {
        bool enabled = false;
        QString sourceIp, multicastIp, interfaceIp;  // (source and multicast "" when none)
        int port = 5004;
    } leg[2];
};

// A registry DNS-SD offered.
struct Registry {
    QString url;  // "http://host:port"
    int priority = 100;
    QString name;
};

// (the engine has no moc: callbacks rather than signals)
struct MdnsHeard;  // (a multicast DNS datagram, read: render/Nmos.cpp)

class Node : public QObject {
public:
    explicit Node(QObject* parent = nullptr);
    ~Node() override;

    // Starts the APIs (and registration); false and why when the port cannot be had.
    bool start(const NodeOptions& o, QString* error = nullptr);
    void stop();  // (unregistering first, when registered)
    bool running() const;
    int port() const;
    QString apiUrl() const;  // "http://address:port"
    int clientCount() const { return clientCount_ ? clientCount_() : 0; }  // the APIs' open connections

    // What the senders send, and where: the reference output's format and the options it sends with; `active`
    // whether it is sending. Changing them changes the resources (and tells the registry).
    void setStreams(const st2110::VideoFormat& video, const st2110::AudioFormat& audio, const st2110::SenderOptions& o, bool active);
    st2110::SenderOptions activeOptions() const { return options_; }

    // The registry in use ("" when none), and those DNS-SD offered at the last look.
    QString registry() const;
    std::vector<Registry> registries() const { return registries_; }
    bool registered() const { return registered_; }
    // Why the Node is not announced by multicast DNS ("" when it is, or was not asked to be).
    QString mdnsError() const { return mdnsError_; }
    // The thread multicast DNS datagrams are read and parsed on (not the Node's: only what concerns the Node or the
    // registries it browses for is handed to it), and how many it has read there this run (null and 0 without one).
    QThread* mdnsThread() const;
    int mdnsDatagrams() const;
    // Datagrams for the Node let go on that thread this run because as many as the Node takes at once were already
    // waiting for it (a flood, or the Node's thread held up).
    int mdnsDropped() const;

    // Ids, kept from one run to the next (made from the host name and label).
    QUuid nodeId() const { return nodeId_; }
    QUuid deviceId() const { return deviceId_; }
    QUuid senderId(int stream) const;  // 0 video, 1 audio, 2 data

    // An HTTP request answered as the APIs answer it (the server's own handling; tests call it directly too).
    struct Response {
        int code = 200;
        QByteArray body;
        QByteArray contentType = "application/json";
        QList<QPair<QByteArray, QByteArray>> headers;
    };
    Response handle(const QByteArray& method, const QString& path, const QByteArray& body);

    // A sender's activation changed where (or whether) the streams go: the options to send with now.
    std::function<void(const st2110::SenderOptions&)> onActivated;
    // A receiver's activation changed what it takes.
    std::function<void(const ReceiverConnection&)> onReceiverActivated;
    QUuid receiverId(int stream) const;  // 0 video, 1 audio, 2 data
    ReceiverConnection receiverConnection(int stream) const;
    // The streams the active receivers take, as their transport files describe them and their parameters place them
    // (a receiver with no transport file, or one Montage cannot read, left out).
    std::vector<st2110::SdpStream> receiverStreams(QString* why = nullptr) const;
    // The interfaces to join those paths on: receiver `stream`'s enabled legs' in turn, as its paths are (with the
    // second leg alone, its interface is the first path's).
    QStringList receiverInterfaces(int stream = 0) const;
    std::function<void(bool registered)> onRegistered;
    // Finds a name's addresses without holding this thread up, handing them (none: not found) to its second argument
    // (null: the system's resolver; tests give their own).
    std::function<void(const QString& name, std::function<void(const QList<QHostAddress>&)>)> lookUp;

private:
    struct Leg {
        QString sourceIp = QStringLiteral("auto"), destinationIp = QStringLiteral("auto");
        QJsonValue sourcePort = QStringLiteral("auto"), destinationPort = QStringLiteral("auto");
        bool rtpEnabled = true;
    };
    struct Connection {
        QUuid id;
        int stream = 0;
        QJsonValue receiverId;  // (null)
        bool masterEnable = true;
        Leg leg[2];  // (the second when the output sends on two paths)
        // Staged, and when it is to happen.
        QJsonValue stagedReceiverId;
        bool stagedMasterEnable = true;
        Leg stagedLeg[2];
        QJsonValue mode, requestedTime;  // (null when none scheduled)
        int64_t activationNs = 0;
        QTimer* timer = nullptr;
        QString lastActivation;  // the activation_time last made (active's)
        QString lastMode, lastRequested;
        QString version;  // the IS-04 sender's
    };

    QJsonObject nodeResource() const;
    QJsonObject deviceResource() const;
    QJsonArray sourceResources() const;
    QJsonArray flowResources() const;
    QJsonArray senderResources() const;
    QJsonObject senderResource(int stream) const;
    QJsonArray receiverResources() const;
    QJsonObject connectionJson(const Connection& c, bool staged) const;
    QJsonObject legJson(const Leg& l, int stream, int index, bool resolve) const;
    int senderLegs() const { return options_.redundant ? 2 : 1; }
    QJsonArray legsJson(const Leg* legs, int stream, bool resolve) const;
    QJsonArray constraintsJson(int stream) const;
    QString transportFile(int stream) const;
    Response patchStaged(Connection& c, const QJsonObject& patch, bool bulk);
    void activate(Connection& c, const QString& mode);
    void applyActive();
    QString newVersion();
    st2110::Endpoint endpointOf(int stream, int leg = 0) const;
    QString interfaceName(int leg = 0) const;
    QString sourceAddress(int leg = 0) const;

    // Receivers.
    struct RLeg {
        QJsonValue sourceIp = QJsonValue::Null, multicastIp = QJsonValue::Null;
        QString interfaceIp = QStringLiteral("auto");
        QJsonValue destinationPort = QStringLiteral("auto");
        bool rtpEnabled = true;
    };
    struct RConn {
        QUuid id;
        int stream = 0;
        QJsonValue senderId = QJsonValue::Null;
        bool masterEnable = false;
        RLeg leg[2];
        QJsonValue fileData = QJsonValue::Null, fileType = QJsonValue::Null;
        QJsonValue stagedSenderId = QJsonValue::Null;
        bool stagedMasterEnable = false;
        RLeg stagedLeg[2];
        QJsonValue stagedFileData = QJsonValue::Null, stagedFileType = QJsonValue::Null;
        QJsonValue mode = QJsonValue::Null, requestedTime = QJsonValue::Null;
        int64_t activationNs = 0;
        QTimer* timer = nullptr;
        QString lastActivation, lastMode, lastRequested;
        QString version;
    };
    QJsonObject receiverResource(const RConn& r) const;
    QJsonObject receiverJson(const RConn& r, bool staged) const;
    QJsonObject rlegJson(const RLeg& l, int index, bool resolve) const;
    QJsonArray receiverConstraints() const;
    QString legInterface(int index) const;  // the address of leg `index`'s interface
    Response patchReceiver(RConn& r, const QJsonObject& patch);
    void activateReceiver(RConn& r, const QString& mode);
    Response putTarget(RConn& r, const QJsonObject& sender);
    std::vector<RConn> receivers_;

    // Multicast DNS: the Node announced (and answered for), registries browsed for in "local".
    struct Mdns;
    std::unique_ptr<Mdns> mdns_;
    void startMdns();
    void announceNode();
    void mdnsSend(const QByteArray& message, const QHostAddress& to, quint16 port);
    void mdnsHeard(int run, const MdnsHeard& heard);
    QByteArray mdnsTxt() const;
    void mdnsChanged(int kind);  // a resource of kind `kind` (IS-04's ver_ order, -1 none) changed: announced again
    void browseRegistries(std::function<void(std::vector<Registry>)> done);
    int mdnsVersions_[6] = {};
    QString mdnsError_;

    // Registration.
    void discover();
    void lookupDone();
    void registerAll();
    void postNext();
    void heartbeat();
    void registryFailed();
    void resourceChanged(const QString& type, const QJsonObject& data);

    NodeOptions o_;
    QTcpServer* server_ = nullptr;
    QString pageDomain_;  // the search domain, whose local pages may change connections (localNetworkOrigin)
    QStringList allowedPages_;  // the allowed controllers' origins, as controllerOrigin gives them
    QByteArrayList refusedPages_;  // pages refused this run and told of in the log (a few, each once)
    void tellRefused(const QByteArray& origin, const QString& why);
    // The names pages came from, and their addresses: asked for once and kept a minute.
    struct Named {
        bool known = false;
        QList<QHostAddress> addresses;
        qint64 askedMs = 0;
        std::vector<std::function<void()>> waiting;  // (requests held until they are known)
    };
    std::map<QString, Named> named_;
    // `name`'s addresses once known; until then null, and `then` called when they are (never, once the run ends).
    const QList<QHostAddress>* addressesOf(const QString& name, std::function<void()> then);
    QTcpServer* here_ = nullptr;  // the same APIs on 127.0.0.1, for a controller on this computer (null: server_ is there)
    std::function<int()> clientCount_;
    QNetworkAccessManager* net_ = nullptr;
    QTimer* heartbeat_ = nullptr;
    QTimer* rediscover_ = nullptr;
    QObject* run_ = nullptr;  // this run's DNS-SD lookups (gone with it)
    QString address_;
    QUuid nodeId_, deviceId_;
    QUuid sourceIds_[3], flowIds_[3];
    std::vector<Connection> connections_;
    QString nodeVersion_, deviceVersion_, sourceVersion_[3], flowVersion_[3];
    int64_t lastVersion_ = 0;
    st2110::VideoFormat video_;
    st2110::AudioFormat audio_;
    st2110::SenderOptions options_;
    bool active_ = false;
    std::vector<Registry> registries_;
    int registryIndex_ = -1;
    bool registered_ = false, registering_ = false;
    std::vector<std::pair<QString, QJsonObject>> queue_;  // resources to POST, in order
    bool deleteFirst_ = false;
    int lookups_ = 0;
    bool browsedMdns_ = false;  // (the last look for registries was by multicast DNS)
    int mdnsRetryMs_ = 2000;    // (and the wait before the next, doubling while none is found: RFC 6762's 5.2)
    std::vector<Registry> found_;
    bool stopping_ = false;
};

// A DNS name in a multicast DNS message at `at` (compression pointers followed, 32 at most), `at` moved past it; false
// when it runs off the message or is longer than 255 octets (RFC 1035), however its pointers make it.
bool readDnsName(const QByteArray& message, int& at, QString& out);

}  // namespace montage::nmos
