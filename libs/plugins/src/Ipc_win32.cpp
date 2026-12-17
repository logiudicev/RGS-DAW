// Plugin hosting IPC for Windows. See Ipc.h.
//
// Streams are pairs of anonymous pipes (read timeouts by peeking), shared
// memory is a page-file mapping, signals are auto-reset events, and the host
// is started with CreateProcess, inheriting only the handles it is given.

#include "rgsdaw/plugins/Ipc.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <map>

namespace rgsdaw::plugins::ipc {

namespace {

HANDLE H(Native n) { return reinterpret_cast<HANDLE>(n); }
Native N(HANDLE h) { return reinterpret_cast<Native>(h); }

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string LastErrorText() {
    const DWORD code = GetLastError();
    char buffer[512] = {};
    const DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, buffer,
                                   sizeof(buffer), nullptr);
    std::string text = n > 0 ? std::string(buffer, n) : "error " + std::to_string(code);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == '.')) text.pop_back();
    return text;
}

SECURITY_ATTRIBUTES Inheritable() {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    return sa;
}

void KeepToOurselves(HANDLE h) { SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0); }

// Our side of a pipe stays in this process; the child's side is inheritable.
bool MakePipe(HANDLE& read, HANDLE& write, bool childReads, std::string& error) {
    SECURITY_ATTRIBUTES sa = Inheritable();
    if (!CreatePipe(&read, &write, &sa, 1 << 16)) {
        error = "cannot create a pipe: " + LastErrorText();
        return false;
    }
    KeepToOurselves(childReads ? write : read);
    return true;
}

// Quoting for CommandLineToArgvW / the C runtime's argument parsing.
std::wstring QuoteArgument(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    for (std::size_t i = 0;; ++i) {
        std::size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++backslashes;
            ++i;
        }
        if (i == arg.size()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
        } else {
            out.append(backslashes, L'\\');
        }
        out += arg[i];
    }
    out += L'"';
    return out;
}

// Our environment with NAME=value entries added or replaced, as a block.
std::wstring EnvironmentBlock(const std::vector<std::string>& extra) {
    std::map<std::wstring, std::wstring> vars; // case-insensitive names would be nicer; exact is enough here
    if (wchar_t* env = GetEnvironmentStringsW()) {
        for (const wchar_t* p = env; *p != L'\0'; p += std::wcslen(p) + 1) {
            const std::wstring entry(p);
            const auto eq = entry.find(L'=', 1); // names like "=C:" start with '='
            if (eq != std::wstring::npos) vars[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
        FreeEnvironmentStringsW(env);
    }
    for (const std::string& e : extra) {
        const std::wstring w = Wide(e);
        const auto eq = w.find(L'=');
        if (eq != std::wstring::npos) vars[w.substr(0, eq)] = w.substr(eq + 1);
    }
    std::wstring block;
    for (const auto& [name, value] : vars) {
        block += name + L"=" + value;
        block += L'\0';
    }
    block += L'\0';
    return block;
}

constexpr DWORD kKilledCode = 0xC000013A; // STATUS_CONTROL_C_EXIT: how Kill() ends it

} // namespace

std::string HandleText(Native h) { return std::to_string(static_cast<long long>(h)); }

Native ParseHandle(const std::string& text) {
    char* end = nullptr;
    const long long v = std::strtoll(text.c_str(), &end, 10);
    return end != text.c_str() ? static_cast<Native>(v) : kNone;
}

void CloseHandle(Native h) {
    if (h != kNone && h != 0) ::CloseHandle(H(h));
}

// --- Stream ------------------------------------------------------------------

Stream::~Stream() { Close(); }

Stream::Stream(Stream&& other) noexcept : read_(other.read_), write_(other.write_) {
    other.read_ = other.write_ = kNone;
}

Stream& Stream::operator=(Stream&& other) noexcept {
    if (this != &other) {
        Close();
        read_ = other.read_;
        write_ = other.write_;
        other.read_ = other.write_ = kNone;
    }
    return *this;
}

long Stream::Read(char* buffer, std::size_t n, int timeoutMs) {
    if (read_ == kNone) return -1;
    const DWORD want = static_cast<DWORD>(std::min<std::size_t>(n, 1u << 20));
    if (timeoutMs < 0) {
        DWORD got = 0;
        if (!ReadFile(H(read_), buffer, want, &got, nullptr) || got == 0) return -1;
        return static_cast<long>(got);
    }
    // Anonymous pipes can't time out: peek until something is there.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (true) {
        DWORD available = 0;
        if (!PeekNamedPipe(H(read_), nullptr, 0, nullptr, &available, nullptr)) return -1; // the writer is gone
        if (available > 0) {
            DWORD got = 0;
            if (!ReadFile(H(read_), buffer, std::min(want, available), &got, nullptr) || got == 0) return -1;
            return static_cast<long>(got);
        }
        if (std::chrono::steady_clock::now() >= deadline) return 0;
        Sleep(1);
    }
}

bool Stream::Write(const char* data, std::size_t n) {
    if (write_ == kNone) return false;
    std::size_t sent = 0;
    while (sent < n) {
        DWORD wrote = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(n - sent, 1u << 20));
        if (!WriteFile(H(write_), data + sent, chunk, &wrote, nullptr)) return false;
        sent += wrote;
    }
    return true;
}

void Stream::CloseWrite() {
    if (write_ == kNone) return;
    if (write_ != read_) ::CloseHandle(H(write_));
    write_ = kNone;
}

void Stream::Close() {
    if (read_ != kNone) ::CloseHandle(H(read_));
    if (write_ != kNone && write_ != read_) ::CloseHandle(H(write_));
    read_ = write_ = kNone;
}

bool MakeConnection(Connection& out, std::string& error) {
    HANDLE toChildRead = nullptr, toChildWrite = nullptr, fromChildRead = nullptr, fromChildWrite = nullptr;
    if (!MakePipe(toChildRead, toChildWrite, true, error)) return false;
    if (!MakePipe(fromChildRead, fromChildWrite, false, error)) {
        ::CloseHandle(toChildRead);
        ::CloseHandle(toChildWrite);
        return false;
    }
    out.ours = Stream(N(fromChildRead), N(toChildWrite));
    out.childRead = N(toChildRead);
    out.childWrite = N(fromChildWrite);
    return true;
}

bool MakePipeFromChild(Stream& ours, Native& childWrite, std::string& error) {
    HANDLE read = nullptr, write = nullptr;
    if (!MakePipe(read, write, false, error)) return false;
    ours = Stream(N(read), kNone);
    childWrite = N(write);
    return true;
}

// --- SharedMemory ------------------------------------------------------------

std::unique_ptr<SharedMemory> SharedMemory::Create(std::size_t size, std::string& error) {
    SECURITY_ATTRIBUTES sa = Inheritable();
    const auto big = static_cast<unsigned long long>(size);
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, static_cast<DWORD>(big >> 32),
                                        static_cast<DWORD>(big & 0xFFFFFFFFu), nullptr);
    if (mapping == nullptr) {
        error = "cannot create shared memory: " + LastErrorText();
        return nullptr;
    }
    void* data = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (data == nullptr) {
        error = "cannot map shared memory: " + LastErrorText();
        ::CloseHandle(mapping);
        return nullptr;
    }
    std::unique_ptr<SharedMemory> m(new SharedMemory());
    m->data_ = data;
    m->size_ = size;
    m->handle_ = N(mapping);
    return m;
}

std::unique_ptr<SharedMemory> SharedMemory::Open(Native handle, std::size_t size, std::string& error) {
    void* data = MapViewOfFile(H(handle), FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (data == nullptr) {
        error = "cannot map shared memory: " + LastErrorText();
        return nullptr;
    }
    std::unique_ptr<SharedMemory> m(new SharedMemory());
    m->data_ = data;
    m->size_ = size;
    m->handle_ = handle;
    return m;
}

SharedMemory::~SharedMemory() {
    if (data_ != nullptr) UnmapViewOfFile(data_);
    if (handle_ != kNone) ::CloseHandle(H(handle_));
}

// --- Signal ------------------------------------------------------------------

std::unique_ptr<Signal> Signal::Create(std::string& error) {
    SECURITY_ATTRIBUTES sa = Inheritable();
    HANDLE event = CreateEventW(&sa, FALSE, FALSE, nullptr); // auto-reset: one wake per SetEvent
    if (event == nullptr) {
        error = "cannot create a signal: " + LastErrorText();
        return nullptr;
    }
    std::unique_ptr<Signal> s(new Signal());
    s->handle_ = N(event);
    return s;
}

std::unique_ptr<Signal> Signal::Open(Native handle) {
    std::unique_ptr<Signal> s(new Signal());
    s->handle_ = handle;
    return s;
}

Signal::~Signal() {
    if (handle_ != kNone) ::CloseHandle(H(handle_));
}

void Signal::ChildStarted() noexcept {}

// SetEvent never blocks or allocates: fine on the audio thread.
void Signal::Wake(std::atomic<std::uint32_t>&) noexcept { SetEvent(H(handle_)); }

void Signal::Wait(std::atomic<std::uint32_t>& word, std::uint32_t expected, int timeoutMs) noexcept {
    if (word.load(std::memory_order_acquire) != expected) return;
    WaitForSingleObject(H(handle_), timeoutMs < 0 ? INFINITE : static_cast<DWORD>(timeoutMs));
}

// --- Process -----------------------------------------------------------------

Native ChildHandle(const Spawn& spawn, std::size_t index) { return spawn.inherit[index]; } // inherited handles keep their values

Process::~Process() {
    if (handle_ != kNone) ::CloseHandle(H(handle_));
}

bool Process::Start(const Spawn& spawn, std::string& error) {
    if (spawn.argv.empty()) {
        error = "nothing to run";
        return false;
    }
    std::wstring commandLine;
    for (const std::string& a : spawn.argv) {
        if (!commandLine.empty()) commandLine += L' ';
        commandLine += QuoteArgument(Wide(a));
    }
    std::wstring env = EnvironmentBlock(spawn.env);

    // Only these handles go to the child (not every inheritable one we have).
    std::vector<HANDLE> handles;
    auto add = [&](Native h) {
        if (h == kNone || h == 0) return;
        if (std::find(handles.begin(), handles.end(), H(h)) == handles.end()) handles.push_back(H(h));
    };
    for (const Native h : spawn.inherit) add(h);
    add(spawn.stdoutTo);
    HANDLE nul = INVALID_HANDLE_VALUE;
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    if (spawn.stdoutTo != kNone || spawn.quietStderr) {
        SECURITY_ATTRIBUTES sa = Inheritable();
        nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        si.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = nul;
        si.StartupInfo.hStdOutput = spawn.stdoutTo != kNone ? H(spawn.stdoutTo) : nul;
        si.StartupInfo.hStdError = nul;
        add(N(nul));
    }
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<unsigned char> attrs(attrSize);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
    bool ok = InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attrSize) != 0;
    if (ok && !handles.empty()) {
        ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                       handles.size() * sizeof(HANDLE), nullptr, nullptr) != 0;
    }
    PROCESS_INFORMATION pi{};
    if (ok) {
        // No console window for the host; its plugin windows are its own.
        ok = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, handles.empty() ? FALSE : TRUE,
                            EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, env.data(), nullptr,
                            &si.StartupInfo, &pi) != 0;
    }
    if (!ok) error = "cannot start " + spawn.argv[0] + ": " + LastErrorText();
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if (nul != INVALID_HANDLE_VALUE) ::CloseHandle(nul);
    if (!ok) return false;
    ::CloseHandle(pi.hThread);
    handle_ = N(pi.hProcess);
    id_ = static_cast<long>(pi.dwProcessId);
    started_ = true;
    return true;
}

bool Process::Wait(int timeoutMs) {
    if (!started_ || exited_) return true;
    if (WaitForSingleObject(H(handle_), timeoutMs < 0 ? INFINITE : static_cast<DWORD>(timeoutMs)) != WAIT_OBJECT_0) return false;
    DWORD code = 0;
    GetExitCodeProcess(H(handle_), &code);
    exited_ = true;
    status_ = static_cast<int>(code);
    crashed_ = code >= 0xC0000000u; // an exception (NTSTATUS error), or killed
    return true;
}

void Process::Kill() noexcept {
    if (started_ && !exited_) TerminateProcess(H(handle_), kKilledCode);
}

std::string Process::HowItEnded() const {
    const auto code = static_cast<DWORD>(status_);
    if (code == kKilledCode) return "crashed (killed)";
    if (crashed_) {
        char hex[16];
        std::snprintf(hex, sizeof hex, "0x%08lX", static_cast<unsigned long>(code));
        const char* name = code == 0xC0000005u ? " access violation"
                         : code == 0xC00000FDu ? " stack overflow"
                         : code == 0xC0000409u ? " stack buffer overrun"
                         : code == 0xC000001Du ? " illegal instruction"
                         : code == 0xC0000094u ? " divide by zero"
                                               : "";
        return std::string("crashed (exception ") + hex + name + ")";
    }
    return "plugin host exited (status " + std::to_string(code) + ")";
}

} // namespace rgsdaw::plugins::ipc
