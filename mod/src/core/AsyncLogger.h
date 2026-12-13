#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vanillart::core {

/// Bounded background log writer for non-crash runtime logs
/// (vanillart_calibration.log, vanillart_hitch.log, vanillart_bench.csv).
/// Uses a mutex-swapped double buffer capped at kMaxQueuedEntries so render threads
/// never stall on disk I/O. VEH crash logging remains strictly synchronous.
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
    static void WriteBatch(const std::vector<LogEntry>& batch) noexcept;

    std::mutex              mMutex;
    std::condition_variable mCv;
    std::condition_variable mFlushCv;
    std::vector<LogEntry>   mFrontQueue;
    std::vector<LogEntry>   mBackQueue;
    std::thread             mWorker;
    uint64_t                mEnqueuedSeq = 0ull;
    uint64_t                mFlushedSeq  = 0ull;
    bool                    mStarted     = false;
    bool                    mStop        = false;
};

} // namespace vanillart::core
