#pragma once
#include <spdlog/spdlog.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/null_sink.h>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>

namespace metahead {
class DiagnosticTextSink final : public spdlog::sinks::base_sink<std::mutex> {
public:
    explicit DiagnosticTextSink(const std::filesystem::path& path) : stream(path,std::ios::binary) {
        if (!stream) throw std::runtime_error("diagnostic text file unavailable");
    }
    void close() {
        std::lock_guard lock(mutex_);
        if (stream.is_open()) stream.close();
    }
protected:
    void sink_it_(const spdlog::details::log_msg& message) override {
        if (!stream.is_open()) return;
        spdlog::memory_buf_t bytes;
        formatter_->format(message,bytes);
        stream.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));
    }
    void flush_() override { if (stream.is_open()) stream.flush(); }
private:
    std::ofstream stream;
};

// A game-thread stop closes the sink even if a renderer still holds the old logger.
class DiagnosticLog {
    std::atomic<std::shared_ptr<spdlog::logger>> active;
    std::atomic<bool> enabled{false};
public:
    explicit operator bool() const noexcept { return enabled.load(std::memory_order_relaxed); }
    std::shared_ptr<spdlog::logger> operator->() const {
        if (auto log=active.load()) return log;
        static const auto quiet=[] {
            auto out=std::make_shared<spdlog::logger>("MetaHeadIdle",std::make_shared<spdlog::sinks::null_sink_mt>());
            out->set_level(spdlog::level::off); return out;
        }();
        return quiet;
    }
    void start(const std::filesystem::path& path) {
        auto log=std::make_shared<spdlog::logger>("MetaHeadFramework",std::make_shared<DiagnosticTextSink>(path));
        log->flush_on(spdlog::level::warn); active.store(std::move(log)); enabled.store(true);
    }
    void stop() {
        enabled.store(false);
        if (auto log=active.exchange({}))
            std::static_pointer_cast<DiagnosticTextSink>(log->sinks().front())->close();
    }
};
}
