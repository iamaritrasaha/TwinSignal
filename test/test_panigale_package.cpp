// Host validation for the bundled Panigale V4 TSAN package.
// Build from the repository root:
//   g++ -std=c++17 -Wall -Wextra -Isrc -I. test/test_panigale_package.cpp -o /tmp/test_panigale && /tmp/test_panigale
#include <cassert>
#include <cstdio>

#include "../examples/panigale_v4/twinsignal_panigale_package.h"
#include "../src/twinsignal_animation.h"

int main() {
  TwinSignalAnimation::SequenceEngine engine;
  const auto result = engine.replace(
      TwinSignalPanigale::PACKAGE, TwinSignalPanigale::PACKAGE_BYTES);
  if (result != TwinSignalAnimation::Result::Ok) {
    std::fprintf(stderr, "Panigale TSAN package rejected: result=%u\n",
                 static_cast<unsigned>(result));
    return 1;
  }
  std::printf("Panigale TSAN package accepted (%zu bytes, sequence 0x%08lX).\n",
              TwinSignalPanigale::PACKAGE_BYTES,
              static_cast<unsigned long>(TwinSignalPanigale::SEQUENCE_ID));
  return 0;
}
