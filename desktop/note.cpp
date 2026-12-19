#include "note.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>
#include <utility>

namespace note {
namespace {
struct Job { std::wstring text; HWND owner; UINT message; };
std::mutex mutex;
std::condition_variable ready;
std::deque<Job> jobs;
std::thread worker;
bool stopping = false;
constexpr size_t limit = 16 * 1024;

std::wstring directory() {
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (!n) throw std::runtime_error("LOCALAPPDATA is unavailable");
    std::wstring p(n, L'\0');
    DWORD used = GetEnvironmentVariableW(L"LOCALAPPDATA", p.data(), n);
    if (!used || used >= n) throw std::runtime_error("LOCALAPPDATA is unavailable");
    p.resize(used);
    return p + L"\\Perch";
}
void ensureDirectory(const std::wstring& dir) {
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        throw std::runtime_error("Cannot create note directory");
}
bool exists(const std::wstring& p) {
    DWORD attr = GetFileAttributesW(p.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) return true;
    DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return false;
    throw std::runtime_error("Cannot inspect note file");
}
std::wstring read(const std::wstring& p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot open note");
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || size.QuadPart > static_cast<LONGLONG>(limit)) {
        CloseHandle(h); throw std::runtime_error("Invalid note size");
    }
    std::vector<char> bytes(static_cast<size_t>(size.QuadPart));
    DWORD count = 0;
    BOOL ok = bytes.empty() || ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr);
    CloseHandle(h);
    if (!ok || count != bytes.size()) throw std::runtime_error("Cannot read note");
    if (bytes.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (!n) throw std::runtime_error("Invalid UTF-8 note");
    std::wstring result(n, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), result.data(), n))
        throw std::runtime_error("Invalid UTF-8 note");
    return result;
}
WPARAM write(const std::wstring& text) {
    if (text.size() > limit) return 2;
    int n = text.empty() ? 0 : WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!text.empty() && !n) return 1;
    if (n > static_cast<int>(limit)) return 2;
    std::vector<char> bytes(n);
    if (n && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), bytes.data(), n, nullptr, nullptr)) return 1;
    auto dir = directory();
    ensureDirectory(dir);
    auto dest = dir + L"\\note.txt";
    auto draft = dir + L"\\note.draft";
    auto staging = dir + L"\\note.tmp";
    HANDLE h = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 1;
    DWORD written = 0;
    BOOL ok = !n || WriteFile(h, bytes.data(), n, &written, nullptr);
    if (ok && written == static_cast<DWORD>(n)) ok = FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok || written != static_cast<DWORD>(n)) return 1;
    if (!MoveFileExW(staging.c_str(), draft.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 1;
    return MoveFileExW(draft.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : 1;
}
void run() {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex);
            ready.wait(lock, [] { return stopping || !jobs.empty(); });
            if (jobs.empty() && stopping) return;
            job = std::move(jobs.front()); jobs.pop_front();
        }
        WPARAM status = 1;
        try { status = write(job.text); } catch (const std::exception&) {}
        if (job.owner && job.message) PostMessageW(job.owner, job.message, status, 0);
    }
}
}
std::wstring load() {
    auto dir = directory();
    auto draft = dir + L"\\note.draft";
    auto dest = dir + L"\\note.txt";
    if (exists(draft)) {
        auto recovered = read(draft);
        if (!MoveFileExW(draft.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot recover note draft");
        return recovered;
    }
    return exists(dest) ? read(dest) : std::wstring{};
}
void save(std::wstring text, HWND owner, UINT doneMessage) {
    std::lock_guard lock(mutex);
    if (stopping) { if (owner && doneMessage) PostMessageW(owner, doneMessage, 1, 0); return; }
    if (!worker.joinable()) worker = std::thread(run);
    jobs.push_back({std::move(text), owner, doneMessage});
    ready.notify_one();
}
void shutdown() {
    {
        std::lock_guard lock(mutex);
        stopping = true;
    }
    ready.notify_one();
    if (worker.joinable()) worker.join();
}
}
