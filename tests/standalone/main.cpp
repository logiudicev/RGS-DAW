// Host-side smoke test: only songfile's public headers are available here,
// so any include of other RGS-DAW code from those headers fails to compile.
#include "rgsdaw/songfile/ManifestParser.h"
#include "rgsdaw/songfile/ManifestWriter.h"
#include "rgsdaw/songfile/SongFolder.h"

#include <cstdio>

int main() {
    const auto result = rgsdaw::songfile::ParseManifest(R"({
      "schemaVersion": 1, "id": "host-test", "title": "Host Test", "sampleRate": 48000,
      "sections": [ { "id": "a", "kind": "chorus", "tempoBpm": 168,
        "timeSignature": { "beatsPerBar": 4, "beatUnit": 4 }, "bars": 8,
        "stems": [ { "id": "drums", "bus": "drums", "file": "stems/a/drums.ogg" } ] } ]
    })");
    if (!result.Ok()) {
        std::printf("parse failed: %s %s\n", result.errors[0].path.c_str(), result.errors[0].message.c_str());
        return 1;
    }
    const auto again = rgsdaw::songfile::ParseManifest(rgsdaw::songfile::WriteManifest(*result.manifest));
    if (!again.Ok() || !(*again.manifest == *result.manifest)) {
        std::printf("round trip failed\n");
        return 1;
    }
    std::printf("songfile works inside a host project\n");
    return 0;
}
