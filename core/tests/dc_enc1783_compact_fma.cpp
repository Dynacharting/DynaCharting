// ENC-1783 — the COMPACT float64 decode is never fused, proven where fusing CAN
// happen. Treaty pins base + n * step as a rounded multiply then a rounded add.
// On the default x86-64 build no FMA instruction exists, so dc_enc1783_keyed_ingest's
// "never fused" check cannot fail there (review finding). This target compiles
// KeyedRecords.cpp itself with -mfma -ffp-contract=fast (see CMakeLists.txt):
//   1. a CONTROL, an unguarded n * step + base in this same build, must come out
//      fused — otherwise the instrument is not testing anything, and that FAILS;
//   2. decodeCompactFloat64 must still give the two-rounding answer.
// Exit 77 (ctest SKIP, never a pass) only when the CPU has no FMA unit.
#include "dc/manifest/KeyedRecords.hpp"

#include <cstdio>

namespace {
__attribute__((noinline)) double unguarded(int n, double base, double step) {
  return static_cast<double>(n) * step + base;
}
}  // namespace

int main() {
#if defined(__x86_64__) || defined(__i386__)
  if (!__builtin_cpu_supports("fma")) {
    std::printf("SKIP: this CPU has no FMA unit\n");
    return 77;
  }
#endif
  volatile int n = 3;
  volatile double step = 0.1;
  const double base = -(3.0 * 0.1);
  const double control = unguarded(n, base, step);
  const double got = dc::decodeCompactFloat64(n, base, step);
  std::printf("control (unguarded, this build) = %.17g\n", control);
  std::printf("decodeCompactFloat64             = %.17g\n", got);
  int fail = 0;
  if (control == 0.0) {
    std::printf("FAIL: the control was not fused, so this build cannot detect a fused decode\n");
    ++fail;
  }
  if (got != 0.0) {
    std::printf("FAIL: decodeCompactFloat64 fused the multiply and add\n");
    ++fail;
  }
  std::printf("%s\n", fail ? "FAIL" : "OK");
  return fail ? 1 : 0;
}
