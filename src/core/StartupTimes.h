// Montage — how long a start takes, by part: from the process's beginning until the window has been drawn and answers.
//
// Off unless asked for: montage --startup-times, or MONTAGE_STARTUP_TIMES set (to anything; "quit" closes Montage once
// they are printed, for a script that starts it again and again). Printed to standard error once the window answers;
// what is put off until after that is printed as it is done. Kept in this process, never written to a file or sent.
//
// Parts are of the window's thread, one inside another as they are made:
//     startup::Part part("Panels");
#pragma once

#include <string>
#include <vector>

namespace montage::startup {

// At the top of main: whether the times are asked for, from the arguments and the environment.
void begin(int argc, char** argv);
bool printing();
bool quitWhenPrinted();

class Part {
public:
    explicit Part(const char* name);
    ~Part();
    Part(const Part&) = delete;
    Part& operator=(const Part&) = delete;

private:
    int at_ = -1;
};

struct Row {
    std::string name;
    int depth = 0;
    double ms = 0;  // from its beginning to its end, the parts inside it with it
};
// The parts so far, in the order they began (nothing when the times are not asked for).
std::vector<Row> rows();

// The window has been drawn and answers: the parts are printed, with the time of the whole. Again does nothing.
void answered();
// Since the process began, in milliseconds (where the system says when that was; else since begin()).
double sinceStart();

}  // namespace montage::startup
