#include "core/AsyncLogger.h"
#include "core/LogDir.h"

#include <cstdio>
#include <cstring>

namespace vibrantpt::core {

namespace {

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
            // Drop oldest entry so render threads never stall
            mFrontQueue.erase(mFrontQueue.begin());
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
            mFrontQueue.erase(mFrontQueue.begin());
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

void AsyncLogger::Shutdown(bool processTerminating) noexcept {
    try {
        std::vector<LogEntry> leftover;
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
}

void AsyncLogger::WriteBatch(const std::vector<LogEntry>& batch) noexcept {
    for (const auto& entry : batch) {
        if (entry.filePath.empty()) continue;
        FILE* f = std::fopen(entry.filePath.c_str(), entry.overwrite ? "wb" : "ab");
        if (f != nullptr) {
            if (!entry.payload.empty()) {
                std::fwrite(entry.payload.data(), 1u, entry.payload.size(), f);
            }
            std::fclose(f);
        }
    }
}

} // namespace vibrantpt::core
