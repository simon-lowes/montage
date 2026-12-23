// Montage fuzzing — the coverage call GCC's -fsanitize-coverage=trace-pc puts in each basic block of Montage's engine
// in a fuzzing build, for programs that have no fuzz driver to count it (the tests): it does nothing. The standalone
// fuzz driver defines its own, which the linker takes instead (this one is weak, and its library is searched after the
// driver).
extern "C" __attribute__((weak)) void __sanitizer_cov_trace_pc() {}
