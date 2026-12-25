#include "core/AsyncLogger.h"
#include "core/LogDir.h"

#include <cstdio>
#include <cstring>

namespace vibrantpt::core {

namespace {

std::wstring Utf8ToWideLogPath(const std::string& s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string MakeLogFilePath(const char* filename) {
    char logDir[MAX_PATH]{};
    DWORD n = GetLogDirA(MAX_PATH, logDir);
    if (n == 0u || n >= MAX_PATH) {
        return filename ? std::string(filename) : std::string();
    }
    std::string p(logDir, n);
    if (filename != nullptr) {
        p += filename;
    }
    return p;
}

} // namespace

AsyncLogger& AsyncLogger::Instance() noexcept {
    static AsyncLogger* sInstance = new AsyncLogger();
    return *sInstance;
}

void AsyncLogger::EnsureStartedLocked() {
    if (mStarted || mStop) return;
    mStarted = true;
    mWorker = std::thread([this]() { WorkerLoop(); });
}

void AsyncLogger::EnqueueAppend(const std::string& filePath, std::string payload) noexcept {
    if (filePath.empty() || payload.empty()) return;
    try {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mStop) return;
        EnsureStartedLocked();
        if (mFrontQueue.size() >= kMaxQueuedEntries) {
            // O(1) drop oldest entry so render threads never stall
            mFrontQueue.pop_front();
        }
        mFrontQueue.push_back(LogEntry{ filePath, std::move(payload), false });
        ++mEnqueuedSeq;
        mCv.notify_one();
    } catch (...) {
    }
}

void AsyncLogger::EnqueueOverwrite(const std::string& filePath, std::string payload) noexcept {
    if (filePath.empty()) return;
    try {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mStop) return;
        EnsureStartedLocked();
        if (mFrontQueue.size() >= kMaxQueuedEntries) {
            mFrontQueue.pop_front();
        }
        mFrontQueue.push_back(LogEntry{ filePath, std::move(payload), true });
        ++mEnqueuedSeq;
        mCv.notify_one();
    } catch (...) {
    }
}

void AsyncLogger::LogCalibration(const char* line) noexcept {
    if (line == nullptr) return;
    static std::string sCalibPath = MakeLogFilePath("vibrantpt_calibration.log");
    std::string msg(line);
    if (msg.empty() || msg.back() != '\n') {
        msg.push_back('\n');
    }
    EnqueueAppend(sCalibPath, std::move(msg));
}

void AsyncLogger::LogHitch(const std::string& line) noexcept {
    if (line.empty()) return;
    static std::string sHitchPath = MakeLogFilePath("vibrantpt_hitch.log");
    std::string msg = line;
    if (msg.back() != '\n') {
        msg.push_back('\n');
    }
    EnqueueAppend(sHitchPath, std::move(msg));
}

void AsyncLogger::FlushNow() noexcept {
    try {
        std::unique_lock<std::mutex> lock(mMutex);
        if (!mStarted || mStop) return;
        const uint64_t targetSeq = mEnqueuedSeq;
        mCv.notify_one();
        mFlushCv.wait(lock, [this, targetSeq]() {
            return mFlushedSeq >= targetSeq || mStop;
        });
    } catch (...) {
    }
}

void AsyncLogger::CloseAllHandles() noexcept {
    for (auto& [path, f] : mOpenFiles) {
        if (f != nullptr) {
            std::fflush(f);
            std::fclose(f);
        }
    }
    mOpenFiles.clear();
}

void AsyncLogger::Shutdown(bool processTerminating) noexcept {
    try {
        std::deque<LogEntry> leftover;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (!mStarted) return;
            mStop = true;
            if (processTerminating) {
                leftover.swap(mFrontQueue);
            }
        }
        mCv.notify_all();
        mFlushCv.notify_all();

        if (processTerminating) {
            if (!leftover.empty()) {
                WriteBatch(leftover);
            }
            if (mWorker.joinable()) {
                mWorker.detach();
            }
        } else {
            if (mWorker.joinable()) {
                mWorker.join();
            }
            CloseAllHandles();
        }
        mStarted = false;
    } catch (...) {
    }
}

void AsyncLogger::WorkerLoop() {
    while (true) {
        uint64_t batchEndSeq = 0ull;
        {
            std::unique_lock<std::mutex> lock(mMutex);
            mCv.wait(lock, [this]() { return !mFrontQueue.empty() || mStop; });
            if (mFrontQueue.empty() && mStop) {
                break;
            }
            mBackQueue.swap(mFrontQueue);
            batchEndSeq = mEnqueuedSeq;
        }

        WriteBatch(mBackQueue);
        mBackQueue.clear();

        {
            std::lock_guard<std::mutex> lock(mMutex);
            mFlushedSeq = batchEndSeq;
        }
        mFlushCv.notify_all();
    }
    CloseAllHandles();
}

void AsyncLogger::WriteBatch(const std::deque<LogEntry>& batch) noexcept {
    for (const auto& entry : batch) {
        if (entry.filePath.empty()) continue;
        if (entry.overwrite) {
            auto it = mOpenFiles.find(entry.filePath);
            if (it != mOpenFiles.end()) {
                if (it->second != nullptr) std::fclose(it->second);
                mOpenFiles.erase(it);
            }
            const std::wstring wpath = Utf8ToWideLogPath(entry.filePath);
            FILE* f = !wpath.empty() ? _wfopen(wpath.c_str(), L"wb") : std::fopen(entry.filePath.c_str(), "wb");
            if (f != nullptr) {
                if (!entry.payload.empty()) {
                    std::fwrite(entry.payload.data(), 1u, entry.payload.size(), f);
                }
                std::fclose(f);
            }
            continue;
        }
        FILE*& f = mOpenFiles[entry.filePath];
        if (f == nullptr) {
            const std::wstring wpath = Utf8ToWideLogPath(entry.filePath);
            f = !wpath.empty() ? _wfopen(wpath.c_str(), L"ab") : std::fopen(entry.filePath.c_str(), "ab");
        }
        if (f != nullptr && !entry.payload.empty()) {
            std::fwrite(entry.payload.data(), 1u, entry.payload.size(), f);
        }
    }
    for (auto& [path, f] : mOpenFiles) {
        if (f != nullptr) std::fflush(f);
    }
}

} // namespace vibrantpt::core
