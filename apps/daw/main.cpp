// RGS-DAW entry point.
//   --exit-after-first-frame   quit as soon as the first frame is presented
//                              (used by the startup benchmark)
//   --stats                    print frame counts on exit
//   --no-audio                 don't connect to an audio server
//   --open <folder>            open a project, or the project an exported
//                              song folder came from; if RGS-DAW is already
//                              running, that window opens it instead

#include "DawApp.h"
#include "OpenRequests.h"

#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
    rgsdaw::app::AppOptions options;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--exit-after-first-frame") == 0) {
            options.exitAfterFirstFrame = true;
        } else if (std::strcmp(argv[i], "--stats") == 0) {
            options.printStats = true;
        } else if (std::strcmp(argv[i], "--no-audio") == 0) {
            options.noAudio = true;
        } else if (std::strcmp(argv[i], "--open") == 0 && i + 1 < argc) {
            options.openFolder = argv[++i];
        }
    }
    if (!options.openFolder.empty()) {
        std::string error;
        switch (rgsdaw::app::SendOpenRequest(rgsdaw::app::DefaultOpenSocket(), options.openFolder, error)) {
        case rgsdaw::app::OpenSend::Taken:
            return 0; // the running window has it
        case rgsdaw::app::OpenSend::Refused:
            std::fprintf(stderr, "rgs-daw: can't open %s: %s\n", options.openFolder.string().c_str(), error.c_str());
            return 1;
        case rgsdaw::app::OpenSend::NoInstance:
            break; // open it here
        }
    }
    rgsdaw::app::DawApp app(options);
    return app.Run();
}
