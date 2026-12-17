// Montage — where the time of a frame goes: named stages (decoding, compositing, the GPU's part, colour, encoding,
// writing, sound) timed while a measurement runs (render/PerfBudget's 4K budgets), and not at all otherwise. Each stage
// counts its own time only: a stage inside another (decoding inside compositing) is taken out of the outer one, so the
// stages of a frame add up to the frame. Every thread's stages are counted.
#pragma once

#include <map>
#include <string>

namespace montage::stages {

struct Totals {
    std::map<std::string, double> seconds;  // each stage's own time, summed over every call and thread
    std::map<std::string, long> calls;
};

// Starts a measurement (what an earlier one counted is cleared); the stages count until stop(), which returns them.
// One measurement at a time in a process.
void start();
Totals stop();
bool measuring();

// A stage, timed from here to the end of the scope while a measurement runs (nothing otherwise but one atomic read).
// `name` must outlive the measurement (a string literal).
class Scope {
public:
    explicit Scope(const char* name);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    const char* name_ = nullptr;
    Scope* parent_ = nullptr;
    long long start_ = 0;     // steady clock, ns
    long long children_ = 0;  // ns spent in stages inside this one
    bool on_ = false;
};

// Tests: each call of `stage` made that much slower (seconds; 0 none), while a measurement runs, so that a run slower
// than its budget can be made on purpose.
void setDelayForTesting(const std::string& stage, double seconds);

}  // namespace montage::stages
