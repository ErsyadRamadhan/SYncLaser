#pragma once

#include <string>
#include <vector>
#include <mutex>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <iostream>
#include <fstream>
#include <ctime>
#include <algorithm>

namespace laserbridge {

enum class LogLevel {
    Debug = 0,
    Info = 1,
    Warning = 2,
    Error = 3
};

struct LogEntry {
    std::string timestamp;
    LogLevel level = LogLevel::Info;
    std::string source = "core";
    std::string message;
};

class Logger {
public:
    static constexpr size_t kDefaultCapacity = 2048;

    static Logger& instance() {
        static Logger s_instance;
        return s_instance;
    }

    static const char* levelTag(LogLevel level) {
        switch (level) {
            case LogLevel::Debug:   return "DEBUG";
            case LogLevel::Info:    return "INFO";
            case LogLevel::Warning: return "WARN";
            case LogLevel::Error:   return "ERROR";
        }
        return "INFO";
    }

    void log(LogLevel level, const std::string& msg) {
        log(level, "core", msg);
    }

    void log(LogLevel level, const std::string& source, const std::string& msg) {
        const std::string ts = formatTimestamp();

        std::lock_guard<std::mutex> lock(mutex_);
        if (ring_.empty()) {
            ring_.resize(capacity_);
        }

        LogEntry entry{ts, level, source.empty() ? std::string("core") : source, msg};
        ring_[write_pos_] = entry;
        write_pos_ = (write_pos_ + 1) % capacity_;
        if (count_ < capacity_) {
            count_++;
        }
        total_logged_++;

        const char* tag = levelTag(level);

        if (level >= min_print_level_ && console_enabled_) {
            std::cout << "[" << ts << "] [" << tag << "] [" << entry.source << "] " << msg << std::endl;
        }

        if (file_stream_.is_open()) {
            file_stream_ << "[" << ts << "] [" << tag << "] [" << entry.source << "] " << msg << "\n";
            file_stream_.flush();
        }
    }

    void debug(const std::string& msg) { log(LogLevel::Debug, "core", msg); }
    void info(const std::string& msg)  { log(LogLevel::Info,  "core", msg); }
    void warn(const std::string& msg)  { log(LogLevel::Warning, "core", msg); }
    void error(const std::string& msg) { log(LogLevel::Error, "core", msg); }

    void debug(const std::string& source, const std::string& msg) { log(LogLevel::Debug, source, msg); }
    void info(const std::string& source, const std::string& msg)  { log(LogLevel::Info,  source, msg); }
    void warn(const std::string& source, const std::string& msg)  { log(LogLevel::Warning, source, msg); }
    void error(const std::string& source, const std::string& msg) { log(LogLevel::Error, source, msg); }

    // Returns up to max_count most recent log entries in chronological order (oldest -> newest)
    std::vector<LogEntry> getRecentLogs(size_t max_count) const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<LogEntry> out;
        if (count_ == 0 || max_count == 0) return out;

        const size_t n = std::min(count_, max_count);
        out.reserve(n);

        // Index of oldest retained entry
        const size_t oldest = (count_ == capacity_) ? write_pos_ : 0;
        const size_t start = (oldest + (count_ - n)) % capacity_;

        for (size_t i = 0; i < n; ++i) {
            out.push_back(ring_[(start + i) % capacity_]);
        }
        return out;
    }

    std::vector<LogEntry> getEntries() const {
        return getRecentLogs(capacity_);
    }

    void clearLogs() {
        std::lock_guard<std::mutex> lock(mutex_);
        write_pos_ = 0;
        count_ = 0;
    }

    size_t getTotalLoggedCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return total_logged_;
    }

    std::string exportReport() const {
        auto entries = getEntries();
        std::ostringstream ss;
        ss << "=== LaserBridge Diagnostic Log Report ===\n";
        for (const auto& e : entries) {
            ss << "[" << e.timestamp << "] [" << levelTag(e.level) << "] [" << e.source << "] " << e.message << "\n";
        }
        return ss.str();
    }

    bool exportLogsToFile(const std::string& path) const {
        std::ofstream ofs(path, std::ios::out | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs << exportReport();
        return ofs.good();
    }

    bool setFileSink(const std::string& path) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (file_stream_.is_open()) {
            file_stream_.close();
        }
        if (path.empty()) return true;
        file_stream_.open(path, std::ios::out | std::ios::app);
        return file_stream_.is_open();
    }

    void setMinPrintLevel(LogLevel lvl) {
        std::lock_guard<std::mutex> lock(mutex_);
        min_print_level_ = lvl;
    }

    void setConsoleOutputEnabled(bool enabled) {
        std::lock_guard<std::mutex> lock(mutex_);
        console_enabled_ = enabled;
    }

private:
    Logger() : ring_(kDefaultCapacity), capacity_(kDefaultCapacity) {}

    static std::string formatTimestamp() {
        auto now = std::chrono::system_clock::now();
        auto in_time_t = std::chrono::system_clock::to_time_t(now);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;

        std::tm local_tm{};
#ifdef _WIN32
        localtime_s(&local_tm, &in_time_t);
#else
        localtime_r(&in_time_t, &local_tm);
#endif
        std::ostringstream ss;
        ss << std::put_time(&local_tm, "%Y-%m-%d %H:%M:%S")
           << '.' << std::setfill('0') << std::setw(3) << ms.count();
        return ss.str();
    }

    mutable std::mutex mutex_;
    std::vector<LogEntry> ring_;
    size_t capacity_ = kDefaultCapacity;
    size_t write_pos_ = 0;
    size_t count_ = 0;
    size_t total_logged_ = 0;
    LogLevel min_print_level_ = LogLevel::Info;
    bool console_enabled_ = true;
    std::ofstream file_stream_;
};

} // namespace laserbridge
