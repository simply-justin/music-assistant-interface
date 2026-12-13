#pragma once
// The panel's recent log lines, kept in memory for Settings → Logs. Thread-safe: the board feeds
// ESP-IDF's log output in from any task.
#include <string>
#include <vector>

namespace app::log {

constexpr size_t kLines = 200;

void add(std::string line);          // trailing newline and colour codes are dropped
void printf(const char* fmt, ...);   // prints to the console and keeps the line
std::vector<std::string> recent();   // oldest first

}  // namespace app::log
