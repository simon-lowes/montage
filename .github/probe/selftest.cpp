// The tracing itself, tried: a condition variable kept is listed, one destroyed is not, and a refusal is told.
#include "HandleTrace.h"
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <pthread.h>
#include <thread>
int main() {
    handletrace::install();
    handletrace::gen = 1;
    std::mutex m;
    auto once = [&](std::condition_variable& cv) { std::unique_lock l(m); cv.wait_for(l, std::chrono::milliseconds(5)); };
    { std::condition_variable gone; once(gone); }
    auto* kept = new std::condition_variable;
    once(*kept);
    handletrace::report(1, stdout);
    pthread_cond_t c;
    pthread_cond_init(&c, nullptr);
    pthread_mutex_t p = PTHREAD_MUTEX_INITIALIZER;
    std::thread t([&] { pthread_mutex_lock(&p); pthread_cond_wait(&c, &p); pthread_mutex_unlock(&p); });
    Sleep(300);
    pthread_cond_destroy(&c);
    pthread_cond_signal(&c);
    t.join();
    handletrace::report(1, stdout);
    int s = 0, e = 0;
    for (const auto& r : handletrace::recs) if (r.live && r.gen >= 1) (r.kind == 'S' ? s : e)++;
    return handletrace::patched > 0 && handletrace::refused == 1 && s >= 4 && e >= 6 ? 0 : 1;
}
