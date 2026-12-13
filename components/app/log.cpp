#include "app/log.hpp"

#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>

namespace app::log {
namespace {
std::mutex g_mutex;
std::deque<std::string> g_lines;
}  // namespace

void add(std::string line) {
    // ESP-IDF colours its lines: ESC [ ... m
    for (size_t at; (at = line.find('\x1b')) != std::string::npos;) {
        size_t end = line.find('m', at);
        line.erase(at, end == std::string::npos ? std::string::npos : end - at + 1);
    }
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    if (line.empty()) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_lines.push_back(std::move(line));
    if (g_lines.size() > kLines) g_lines.pop_front();
}

void printf(const char* fmt, ...) {
    char buf[256];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, args);
    va_end(args);
    std::fputs(buf, stdout);
    add(buf);
}

std::vector<std::string> recent() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return {g_lines.begin(), g_lines.end()};
}

}  // namespace app::log
