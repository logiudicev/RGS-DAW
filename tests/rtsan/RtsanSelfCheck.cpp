// Proves RealtimeSanitizer is really active in the linux-rtsan build.
// This program allocates inside a RGSDAW_NONBLOCKING function, so RTSan must
// abort it. The CTest entry expects failure; if this ever exits 0, the RT
// checks have silently stopped working.
#include "rgsdaw/core/Realtime.h"

#include <cstdio>
#include <vector>

namespace {

int AllocateOnAudioThread(int n) noexcept RGSDAW_NONBLOCKING {
    std::vector<int> values(static_cast<std::size_t>(n), 1); // must trip RTSan
    return values.empty() ? 0 : values.back();
}

} // namespace

int main(int argc, char**) {
    const int result = AllocateOnAudioThread(argc + 15);
    std::printf("RTSan did not fire (result %d)\n", result);
    return 0;
}
