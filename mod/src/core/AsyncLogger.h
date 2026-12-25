#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace vibrantpt::core {

/// Bounded background log writer for non-crash runtime logs
/// (vibrantpt_calibration.log, vibrantpt_hitch.log, vibrantpt_bench.csv).
/// Uses a mutex-swapped std::deque double buffer capped at kMaxQueuedEntries and
/// persistent file handles so render threads never stall on disk I/O.
class AsyncLogger {
public:
    static constexpr size_t kMaxQueuedEntries = 4096u;

    static AsyncLogger& Instance() noexcept;

    void EnqueueAppend(const std::string& filePath, std::string payload) noexcept;
    void EnqueueOverwrite(const std::string& filePath, std::string payload) noexcept;

    void LogCalibration(const char* line) noexcept;
    void LogHitch(const std::string& line) noexcept;

    /// Blocks until all currently queued entries have been written to disk.
    void FlushNow() noexcept;

    /// Flushes and stops the background writer thread.
    /// If processTerminating is true (Loader Lock / Alt-F4), avoids joining threads.
    void Shutdown(bool processTerminating) noexcept;

private:
    AsyncLogger() = default;
    ~AsyncLogger() { Shutdown(true); }

    struct LogEntry {
        std::string filePath;
        std::string payload;
        bool        overwrite = false;
    };

    void EnsureStartedLocked();
    void WorkerLoop();
    void WriteBatch(const std::deque<LogEntry>& batch) noexcept;
    void CloseAllHandles() noexcept;

    std::mutex                             mMutex;
    std::condition_variable                mCv;
    std::condition_variable                mFlushCv;
    std::deque<LogEntry>                   mFrontQueue;
    std::deque<LogEntry>                   mBackQueue;
    std::unordered_map<std::string, FILE*> mOpenFiles;
    std::thread                            mWorker;
    uint64_t                               mEnqueuedSeq = 0ull;
    uint64_t                               mFlushedSeq  = 0ull;
    bool                                   mStarted     = false;
    bool                                   mStop        = false;
};

} // namespace vibrantpt::core
