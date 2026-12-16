// RGS-DAW entry point.
//   --exit-after-first-frame   quit as soon as the first frame is presented
//                              (used by the startup benchmark)
//   --stats                    print frame counts on exit
//   --no-audio                 don't connect to an audio server

#include "DawApp.h"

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
        }
    }
    rgsdaw::app::DawApp app(options);
    return app.Run();
}
