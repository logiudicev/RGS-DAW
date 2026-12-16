// rgsdaw-bench: measures the performance budgets from the outside (Linux).
//
//   rgsdaw-bench startup <rgs-daw path> <runs> <budget ms>
//       Launches rgs-daw --exit-after-first-frame <runs> times and reports the
//       worst time from launch to the first presented frame (the app prints
//       FIRST_FRAME right after presenting). Fails if the worst run is over budget.
//
//   rgsdaw-bench idle <rgs-daw path> <seconds> <budget percent> [app argument]
//       Launches rgs-daw, lets it settle for 3 s, then reads its CPU time from
//       /proc over <seconds> and reports average CPU use. Fails if over budget.
//       The optional app argument (e.g. --no-audio) is passed to rgs-daw.
//
// Exit codes: 0 within budget, 1 over budget or failed, 77 no display (skip).

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

using Clock = std::chrono::steady_clock;

bool HaveDisplay() {
    return std::getenv("DISPLAY") != nullptr || std::getenv("WAYLAND_DISPLAY") != nullptr;
}

// Starts `app` with one optional argument; stdout goes to the returned pipe.
pid_t Launch(const char* app, const char* arg, int& stdoutFd) {
    int fds[2];
    if (pipe(fds) != 0) {
        return -1;
    }
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        if (arg != nullptr) {
            execl(app, app, arg, static_cast<char*>(nullptr));
        } else {
            execl(app, app, static_cast<char*>(nullptr));
        }
        _exit(127);
    }
    close(fds[1]);
    stdoutFd = fds[0];
    return pid;
}

// utime + stime of a process, in clock ticks.
long long CpuTicks(pid_t pid) {
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string text((std::istreambuf_iterator<char>(stat)), std::istreambuf_iterator<char>());
    const auto close = text.rfind(')'); // the command name may contain spaces
    if (close == std::string::npos) {
        return -1;
    }
    std::istringstream fields(text.substr(close + 2));
    std::string field;
    long long utime = 0;
    long long stime = 0;
    for (int i = 3; i <= 15 && fields >> field; ++i) {
        if (i == 14) utime = std::stoll(field);
        if (i == 15) stime = std::stoll(field);
    }
    return utime + stime;
}

int Startup(const char* app, int runs, double budgetMs) {
    double worst = 0.0;
    for (int run = 0; run < runs; ++run) {
        int out = -1;
        const auto start = Clock::now();
        const pid_t pid = Launch(app, "--exit-after-first-frame", out);
        if (pid < 0) {
            std::printf("FAIL: cannot launch %s\n", app);
            return 1;
        }
        std::string captured;
        char buffer[256];
        double ms = -1.0;
        while (true) {
            const ssize_t n = read(out, buffer, sizeof(buffer));
            if (n <= 0) {
                break;
            }
            captured.append(buffer, static_cast<std::size_t>(n));
            if (ms < 0 && captured.find("FIRST_FRAME") != std::string::npos) {
                ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            }
        }
        close(out);
        int status = 0;
        waitpid(pid, &status, 0);
        if (ms < 0) {
            std::printf("FAIL: run %d never presented a frame (exit status %d)\n", run + 1, status);
            return 1;
        }
        std::printf("run %d: %.1f ms to first frame\n", run + 1, ms);
        worst = ms > worst ? ms : worst;
    }
    std::printf("startup worst of %d: %.1f ms (budget %.0f ms) %s\n", runs, worst, budgetMs,
                worst <= budgetMs ? "OK" : "OVER BUDGET");
    return worst <= budgetMs ? 0 : 1;
}

int Idle(const char* app, double seconds, double budgetPercent, const char* appArg) {
    int out = -1;
    const pid_t pid = Launch(app, appArg, out);
    if (pid < 0) {
        std::printf("FAIL: cannot launch %s\n", app);
        return 1;
    }
    std::this_thread::sleep_for(std::chrono::seconds(3)); // startup and first frame
    const long long before = CpuTicks(pid);
    const auto start = Clock::now();
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    const long long after = CpuTicks(pid);
    const double wall = std::chrono::duration<double>(Clock::now() - start).count();
    kill(pid, SIGTERM);
    int status = 0;
    waitpid(pid, &status, 0);
    close(out);
    if (before < 0 || after < 0) {
        std::printf("FAIL: rgs-daw exited early (status %d)\n", status);
        return 1;
    }
    const double cpuSeconds = static_cast<double>(after - before) / static_cast<double>(sysconf(_SC_CLK_TCK));
    const double percent = 100.0 * cpuSeconds / wall;
    std::printf("idle CPU%s over %.1f s: %.2f%% (budget %.2f%%) %s\n", appArg ? " (no audio)" : "", wall, percent, budgetPercent,
                percent <= budgetPercent ? "OK" : "OVER BUDGET");
    return percent <= budgetPercent ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 5 && argc != 6) {
        std::fprintf(stderr,
                     "usage: rgsdaw-bench startup <rgs-daw> <runs> <budget ms>\n"
                     "       rgsdaw-bench idle <rgs-daw> <seconds> <budget percent> [app argument]\n");
        return 1;
    }
    if (!HaveDisplay()) {
        std::printf("SKIP: no display\n");
        return 77;
    }
    const std::string mode = argv[1];
    if (mode == "startup") {
        return Startup(argv[2], std::atoi(argv[3]), std::atof(argv[4]));
    }
    if (mode == "idle") {
        return Idle(argv[2], std::atof(argv[3]), std::atof(argv[4]), argc == 6 ? argv[5] : nullptr);
    }
    std::fprintf(stderr, "unknown mode %s\n", mode.c_str());
    return 1;
}
