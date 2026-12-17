#pragma once
// What plugin hosting needs from the operating system to run a plugin in
// another process, behind one interface (ADR 0011):
//
//   Stream        the control connection and a scan's output: bytes with
//                 read timeouts. Linux/macOS: a socket or pipe. Windows: a
//                 pair of anonymous pipes.
//   SharedMemory  the audio exchange block (SharedAudio). Linux: memfd.
//                 macOS: an unlinked shm_open object. Windows: a file mapping.
//   Signal        wakes the other process when a request or result is ready.
//                 Linux: a futex on the shared counter. macOS: a pipe.
//                 Windows: an event.
//   Process       starting the host with some handles inherited, waiting for
//                 it, killing it, and saying how it ended.
//
// A child is given its handles as numbers on its command line: ChildHandle()
// says which number a handle has in the child.
//
// Ipc_posix.cpp implements this for Linux and macOS (and the Windows bridge,
// a Winelib program, which is POSIX underneath); Ipc_win32.cpp for Windows.

#include "rgsdaw/core/Realtime.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rgsdaw::plugins::ipc {

using Native = std::intptr_t; // a file descriptor, or a Windows HANDLE
inline constexpr Native kNone = -1;

// Text form of a Native for a command line, and back.
std::string HandleText(Native h);
Native ParseHandle(const std::string& text);

class Stream {
public:
    Stream() = default;
    // read and write may be the same descriptor (a socket).
    Stream(Native read, Native write) : read_(read), write_(write) {}
    ~Stream();
    Stream(Stream&& other) noexcept;
    Stream& operator=(Stream&& other) noexcept;
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;

    bool CanRead() const noexcept { return read_ != kNone; }
    // Up to n bytes: > 0 bytes read, 0 on timeout, -1 at the end of the
    // stream or on an error. timeoutMs -1 waits for ever.
    long Read(char* buffer, std::size_t n, int timeoutMs);
    bool Write(const char* data, std::size_t n);
    // The other side reads the end of the stream (its reads return -1).
    void CloseWrite();
    void Close();
    // For a poll() loop (POSIX only).
    Native ReadHandle() const noexcept { return read_; }

private:
    Native read_ = kNone;
    Native write_ = kNone;
};

// A two-way connection to a child: our end, and the child's read and write
// handles, for it to inherit. Close the child's handles once it has started.
struct Connection {
    Stream ours;
    Native childRead = kNone;
    Native childWrite = kNone;
};
bool MakeConnection(Connection& out, std::string& error);

// A one-way pipe from a child (its standard output): our reading end, and the
// child's writing end.
bool MakePipeFromChild(Stream& ours, Native& childWrite, std::string& error);

void CloseHandle(Native h);

class SharedMemory {
public:
    // Zero-filled, `size` bytes, inheritable.
    static std::unique_ptr<SharedMemory> Create(std::size_t size, std::string& error);
    // The child's side, from the handle it inherited.
    static std::unique_ptr<SharedMemory> Open(Native handle, std::size_t size, std::string& error);
    ~SharedMemory();
    SharedMemory(const SharedMemory&) = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;
    void* Data() const noexcept { return data_; }
    Native Handle() const noexcept { return handle_; }

private:
    SharedMemory() = default;
    void* data_ = nullptr;
    std::size_t size_ = 0;
    Native handle_ = kNone;
};

// Wakes a process sleeping in Wait on a counter in shared memory.
class Signal {
public:
    static std::unique_ptr<Signal> Create(std::string& error);
    static std::unique_ptr<Signal> Open(Native handle);
    ~Signal();
    Signal(const Signal&) = delete;
    Signal& operator=(const Signal&) = delete;
    // Never blocks; safe on the audio thread. Call after changing `word`.
    void Wake(std::atomic<std::uint32_t>& word) noexcept RGSDAW_NONBLOCKING;
    // Sleeps while word == expected, up to timeoutMs. Not for the audio thread.
    void Wait(std::atomic<std::uint32_t>& word, std::uint32_t expected, int timeoutMs) noexcept;
    // To hand to a child (kNone where nothing needs passing: Linux futexes).
    // Call ChildStarted once the child has it.
    Native ChildHandle() const noexcept { return child_ != kNone ? child_ : handle_; }
    void ChildStarted() noexcept; // macOS: closes our copy of the child's end

private:
    Signal() = default;
    Native handle_ = kNone; // Windows: the event. macOS: our end of a socket pair.
    Native child_ = kNone;  // macOS: the end the child inherits
};

struct Spawn {
    std::vector<std::string> argv;    // argv[0]: the program
    std::vector<std::string> env;     // NAME=value, added to or replacing ours
    std::vector<Native> inherit;      // handles the child gets (see ChildHandle)
    Native stdoutTo = kNone;          // the child's standard output, if set
    bool quietStderr = false;         // the child's errors go nowhere
};

// The number the child sees for spawn.inherit[index]: on POSIX the handles
// are moved to descriptors 3, 4, ...; on Windows they keep their values.
Native ChildHandle(const Spawn& spawn, std::size_t index);

class Process {
public:
    Process() = default;
    ~Process(); // doesn't kill or wait; call Kill/Wait first
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    bool Start(const Spawn& spawn, std::string& error);
    bool Running() const noexcept { return started_ && !exited_; }
    long Id() const noexcept { return id_; }
    // True once it has exited (within timeoutMs; -1 waits for ever).
    bool Wait(int timeoutMs);
    void Kill() noexcept;
    // After it exited: whether it crashed, and how it ended, in words
    // ("crashed (signal 11 SIGSEGV)", "crashed (exception 0xC0000005 access
    // violation)", "plugin host exited (status 1)").
    bool Crashed() const noexcept { return crashed_; }
    int ExitStatus() const noexcept { return status_; }
    std::string HowItEnded() const;

private:
    bool started_ = false;
    bool exited_ = false;
    bool crashed_ = false;
    bool signalled_ = false; // POSIX: ended by a signal
    int status_ = 0;     // exit status, or the signal / exception code when crashed
    long id_ = -1;
    [[maybe_unused]] Native handle_ = kNone; // Windows: the process handle
};

} // namespace rgsdaw::plugins::ipc
