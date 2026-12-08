// A stand-in for a display probe's spot-reading program, for the tests of render/MonitorCalibration.h's
// calibrateWithProbe: run with "-e -O" (and "-N" after the first reading) it "measures" the colour a test shows, on a
// simulated wide-gamut display of its own, and prints the reading as such a program does ("Result is XYZ: X Y Z, D50
// Lab: L a b", cd/m²). A test program built with the tests, never with Montage; it answers as a probe would, so
// Montage's side of it can be checked without one.
//
// The colour shown: three code values (0..1) in the file MONTAGE_TEST_PATCH names. Each run's arguments are added as a
// line to the file MONTAGE_TEST_PROBE_LOG names, if any. MONTAGE_TEST_PROBE_MODE: "fail" (no instrument: exit 1),
// "silent" (prints nothing), "calibrate-first" (a run without -N only calibrates the instrument, with no reading).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

const char* env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

// The display: each code value leaks a little into its neighbours' (before the response), each channel has its own
// response (gamma 2.4, 2.2, 2.3), wide primaries, a white off D65 at 160 cd/m², black 0.15 cd/m², and a reading's
// noise of 0.1 % (repeatable: drawn from the colour).
void display(const double code[3], double xyz[3]) {
    const double leak[9] = {0.97, 0.03, 0.0, 0.02, 0.96, 0.02, 0.0, 0.03, 0.97};
    const double gamma[3] = {2.4, 2.2, 2.3};
    double lin[3];
    for (int r = 0; r < 3; ++r) {
        double v = 0;
        for (int c = 0; c < 3; ++c) v += leak[r * 3 + c] * std::fmin(1.0, std::fmax(0.0, code[c]));
        lin[r] = std::pow(std::fmax(0.0, v), gamma[r]);
    }
    // Primaries (x, y) and white, as a matrix from linear RGB to XYZ with white Y = 1.
    const double xy[4][2] = {{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}, {0.3160, 0.3350}};
    double P[9];
    for (int c = 0; c < 3; ++c) {
        P[0 * 3 + c] = xy[c][0] / xy[c][1], P[1 * 3 + c] = 1, P[2 * 3 + c] = (1 - xy[c][0] - xy[c][1]) / xy[c][1];
    }
    const double W[3] = {xy[3][0] / xy[3][1], 1, (1 - xy[3][0] - xy[3][1]) / xy[3][1]};
    // (scale each primary so they sum to the white: Cramer's rule)
    auto det = [](const double m[9]) {
        return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    };
    const double d = det(P);
    double S[3];
    for (int c = 0; c < 3; ++c) {
        double m[9];
        std::memcpy(m, P, sizeof m);
        for (int r = 0; r < 3; ++r) m[r * 3 + c] = W[r];
        S[c] = det(m) / d;
    }
    const double white = 160, black[3] = {0.15 * 0.28 / 0.30, 0.15, 0.15 * 0.42 / 0.30};
    unsigned h = 2166136261u;
    for (int c = 0; c < 3; ++c) h = (h ^ unsigned(std::lround(code[c] * 1e6))) * 16777619u;
    for (int r = 0; r < 3; ++r) {
        double v = 0;
        for (int c = 0; c < 3; ++c) v += P[r * 3 + c] * S[c] * lin[c];
        h = h * 1664525u + 1013904223u;
        const double noise = 1 + 0.001 * (double(h >> 8) / double(1u << 24) * 2 - 1);
        xyz[r] = (white * v + black[r]) * noise;
    }
}

}  // namespace

int main(int argc, char** argv) {
    bool emissive = false, once = false, noCalibration = false;
    std::string line;
    for (int i = 1; i < argc; ++i) {
        line += (i > 1 ? " " : "") + std::string(argv[i]);
        if (!std::strcmp(argv[i], "-e")) emissive = true;
        if (!std::strcmp(argv[i], "-O")) once = true;
        if (!std::strcmp(argv[i], "-N")) noCalibration = true;
    }
    if (*env("MONTAGE_TEST_PROBE_LOG"))
        if (FILE* f = std::fopen(env("MONTAGE_TEST_PROBE_LOG"), "ab")) {
            std::fprintf(f, "%s\n", line.c_str());  // (binary, so Windows writes no \r before it)
            std::fclose(f);
        }
    const std::string mode = env("MONTAGE_TEST_PROBE_MODE");
    if (mode == "silent") return 0;
    std::printf("Spot read stand-in (a test program)\n");
    if (mode == "fail") {
        std::printf("Error - no instrument found\n");
        return 1;
    }
    if (!emissive || !once) {
        std::printf("usage: [options] -e -O (the stand-in reads emissively, once)\n");
        return 1;
    }
    if (mode == "calibrate-first" && !noCalibration) {
        std::printf("Instrument calibration complete\r\n");
        return 0;
    }
    double code[3] = {0, 0, 0};
    if (FILE* f = std::fopen(env("MONTAGE_TEST_PATCH"), "r")) {
        if (std::fscanf(f, "%lf %lf %lf", &code[0], &code[1], &code[2]) != 3) code[0] = code[1] = code[2] = 0;
        std::fclose(f);
    }
    double xyz[3];
    display(code, xyz);
    std::printf("Measuring the patch\n");
    std::fflush(stdout);
    // (the reading's line in two writes, as a pipe may deliver it)
    std::printf("\n Result is XYZ: %f %f", xyz[0], xyz[1]);
    std::fflush(stdout);
    std::printf(" %f, D50 Lab: %f %f %f\n", xyz[2], 0.0, 0.0, 0.0);
    return 0;
}
