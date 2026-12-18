#include "conf_file.h"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <system_error>

namespace fht::settings {

namespace {

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

// Where the value part ends: at an inline comment (" #", the tracker's and the driver's rule) or the line's end.
size_t value_end(const std::string& line, size_t from) {
    for (size_t i = from; i < line.size(); ++i)
        if (line[i] == '#' && (i == 0 || std::isspace(static_cast<unsigned char>(line[i - 1])))) return i;
    return line.size();
}

}  // namespace

bool parse_line(const std::string& line, std::string& key, std::string& value) {
    std::string t = trim(line);
    if (t.empty() || t[0] == '#') return false;
    size_t eq = line.find('=');
    if (eq == std::string::npos) return false;
    key = trim(line.substr(0, eq));
    value = trim(line.substr(eq + 1, value_end(line, eq + 1) - eq - 1));
    return !key.empty();
}

std::string replace_value(const std::string& line, const std::string& value) {
    size_t eq = line.find('=');
    if (eq == std::string::npos) return line;
    std::string comment = line.substr(value_end(line, eq + 1));
    return line.substr(0, eq) + "= " + value + (comment.empty() ? "" : "  " + comment);
}

bool ConfFile::read() {
    lines_.clear();
    values_.clear();
    std::error_code ec;
    mtime_ = std::filesystem::last_write_time(path_, ec);
    std::ifstream f(path_);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines_.push_back(line);
        std::string k, v;
        if (parse_line(line, k, v)) values_[k] = v;  // later lines win, as in the readers
    }
    return true;
}

bool ConfFile::load() {
    edits_.clear();
    dirty_ = false;
    return read();
}

bool ConfFile::poll() {
    std::error_code ec;
    auto t = std::filesystem::last_write_time(path_, ec);
    if (ec || t == mtime_) return false;
    read();
    for (const auto& kv : edits_) apply(kv.first, kv.second);
    return true;
}

std::string ConfFile::get(const std::string& key, const std::string& def) const {
    auto it = values_.find(key);
    return it == values_.end() || it->second.empty() ? def : it->second;
}

void ConfFile::set(const std::string& key, const std::string& value) {
    auto it = values_.find(key);
    if (it != values_.end() && it->second == value) return;
    apply(key, value);
    edits_[key] = value;
    dirty_ = true;
}

void ConfFile::apply(const std::string& key, const std::string& value) {
    values_[key] = value;
    // The last line with this key is the one that counts.
    for (size_t i = lines_.size(); i-- > 0;) {
        std::string k, v;
        if (parse_line(lines_[i], k, v) && k == key) {
            lines_[i] = replace_value(lines_[i], value);
            return;
        }
    }
    // Not in the file: under its commented-out example ("# key = ...") if there is one, else at the end.
    for (size_t i = lines_.size(); i-- > 0;) {
        std::string t = trim(lines_[i]);
        if (t.size() < 2 || t[0] != '#') continue;
        std::string k, v;
        if (parse_line(trim(t.substr(1)), k, v) && k == key) {
            lines_.insert(lines_.begin() + static_cast<long>(i) + 1, key + " = " + value);
            return;
        }
    }
    lines_.push_back(key + " = " + value);
}

bool ConfFile::save(std::string& error) {
    if (!dirty_) return true;
    // The file as it is now, with only our changes on top (not the copy read when the page opened).
    read();
    for (const auto& kv : edits_) apply(kv.first, kv.second);
    std::error_code ec;
    std::filesystem::create_directories(path_.parent_path(), ec);
    std::filesystem::path tmp = path_;
    tmp += ".fht_settings.tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) { error = "can't write " + tmp.string(); return false; }
        for (const std::string& l : lines_) f << l << '\n';
        if (!f.flush()) { error = "can't write " + tmp.string(); return false; }
    }
    std::filesystem::rename(tmp, path_, ec);
    if (ec) { error = "can't replace " + path_.string() + ": " + ec.message(); return false; }
    mtime_ = std::filesystem::last_write_time(path_, ec);
    edits_.clear();
    dirty_ = false;
    return true;
}

}  // namespace fht::settings
