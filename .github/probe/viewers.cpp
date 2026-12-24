#include "HandleTrace.h"
// N review viewers, one after another, against one stream: the soak's last part alone.
#include "core/Model.h"
#include "core/ResourceUse.h"
#include "render/RemoteReview.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QTcpServer>
#include <QThread>
#include <QUdpSocket>
#include <cstdio>
#include <functional>
#include <memory>
using namespace montage; using namespace montage::output;
static int freePort(bool udp) { if (udp) { QUdpSocket u; u.bind(QHostAddress::LocalHost, 0); return u.localPort(); } QTcpServer t; t.listen(QHostAddress::LocalHost, 0); return t.serverPort(); }
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    handletrace::install();
    const int n = argc > 1 ? atoi(argv[1]) : 40;
    std::string err;
    Project p = makeDefaultProject(); Sequence& s = *p.active(); s.width = 160, s.height = 90, s.fps = {24, 1}, s.sampleRate = 48000;
    auto pic = std::make_shared<Image>(160, 90); for (auto& v : pic->px) v = 0.5f; const std::shared_ptr<const Image> shown = pic;
    auto stream = std::make_shared<StreamBackend>(); StreamSettings srt; srt.address = "srt://127.0.0.1:" + std::to_string(freePort(true)); srt.passphrase = generatePassphrase(); srt.hardware = false; srt.bitrateKbps = 2000; srt.markersPort = freePort(false);
    stream->setSettings(srt); stream->setSequence(s.id);
    Scheduler sched(stream); Config cfg; cfg.depth = 8; cfg.audioChannels = 2;
    if (!sched.start(stream->devices()[0], Mode{"stream", 160, 90, {24, 1}, false, 0}, s, cfg, &err)) { printf("start: %s\n", err.c_str()); return 1; }
    sched.setAudioSource([](int64_t, int f, int c, float* o) { std::fill(o, o + size_t(f) * size_t(c), 0.0f); });
    FrameTime sub = -1; QElapsedTimer clock; clock.start();
    auto until = [&](const std::function<bool()>& done) { QElapsedTimer t; t.start(); while (!done() && t.elapsed() < 20000) { const FrameTime now = clock.elapsed() * 24 / 1000; sched.setPosition(now, 1); while (sub < now + 3) sched.submit(++sub, shown); QThread::msleep(5); } return done(); };
    int ok = 0;
    for (int i = 0; i < n; ++i) { handletrace::install(); handletrace::gen = i + 1; { ReviewReceiver rx; if (!rx.start(srt.address, srt.passphrase, 120, false, &err)) { printf("rx: %s\n", err.c_str()); break; } ok += until([&] { return rx.status().pictures >= 10; }); } until([&] { return stream->receivers() == 0; }); if (i % 8 == 7) { printf("%d viewers, %d ok: %s\n", i + 1, ok, describe(resourceUse()).c_str()); fflush(stdout); } }
    until([&, t = std::make_shared<QElapsedTimer>()]() mutable { if (!t->isValid()) t->start(); return t->elapsed() > 3000; });
    handletrace::report(7, stdout);
    sched.stop();
}
