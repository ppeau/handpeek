// fht_settings: one settings file (handtracking.conf or driver.txt), edited in place: a changed key's line gets the new
// value and keeps its comments; a key the file doesn't have yet is added at the end. Saved atomically (temp + rename),
// so the tracker and the driver never read half a file. Only the keys changed here are written: save() re-reads the
// file first, so lines someone else changed in the meantime (an editor, the installer) are kept.
#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace fht::settings {

class ConfFile {
public:
    explicit ConfFile(std::filesystem::path path) : path_(std::move(path)) {}
    const std::filesystem::path& path() const { return path_; }

    bool load();  // false if the file is missing (then everything reads as its default)
    // Reloads if the file changed on disk (someone edited it, or the installer); true if it did. Unsaved changes made
    // here are put back on top.
    bool poll();
    std::string get(const std::string& key, const std::string& def) const;
    // Changes one value; written by save().
    void set(const std::string& key, const std::string& value);
    bool dirty() const { return dirty_; }
    bool save(std::string& error);

private:
    bool read();                                              // the file -> lines_, values_ (edits_ untouched)
    void apply(const std::string& key, const std::string& v);  // one value into lines_ / values_
    std::filesystem::path path_;
    std::vector<std::string> lines_;
    std::map<std::string, std::string> values_;
    std::map<std::string, std::string> edits_;  // changed here, not saved yet
    std::filesystem::file_time_type mtime_{};
    bool dirty_ = false;
};

// Splits "key = value  # comment" -> key, value (both trimmed); false for comments and blank lines.
bool parse_line(const std::string& line, std::string& key, std::string& value);
// The same line with only the value replaced (spacing and comments kept).
std::string replace_value(const std::string& line, const std::string& value);

}  // namespace fht::settings
