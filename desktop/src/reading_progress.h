#pragma once

#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <string_view>

namespace prismt {

struct ReaderState;
struct ReadingPosition {
    int page = 0, layout = 0;
    bool rtl = false, raw = false;
    float offset = 0, zoom = 1;
    bool fit_width = false;
    bool operator==(const ReadingPosition&) const = default;
};

// Keep the most recent position for each open book until the writer drains it.
class ReadingProgress {
public:
    explicit ReadingProgress(std::string directory = {});
    ~ReadingProgress();
    void resume(ReaderState& reader, std::string_view key);
    void save(const ReaderState& reader);
    int bookmark(std::string_view key, int count);
    bool flush();

private:
    std::string path_for(std::string_view key) const;
    std::optional<ReadingPosition> load(const std::string& path, int count);
    void run();
    std::string directory_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::string, ReadingPosition> pending_;
    bool stopping_ = false, failed_ = false;
    std::thread writer_;
};
} // namespace prismt
