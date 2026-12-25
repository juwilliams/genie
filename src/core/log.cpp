#include "core/log.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

namespace genie::log {
namespace {

std::mutex g_mutex;
Level g_level = Level::Info;
std::ofstream g_file;
std::function<void(std::string_view)> g_listener;
std::thread::id g_listening; // the thread it was set on: the only one heard

const char* level_name(Level level)
{
    switch (level) {
    case Level::Trace: return "TRACE";
    case Level::Debug: return "DEBUG";
    case Level::Info: return "INFO ";
    case Level::Warn: return "WARN ";
    case Level::Error: return "ERROR";
    }
    return "?????";
}

} // namespace

void set_level(Level level) { g_level = level; }
Level level() { return g_level; }

bool parse_level(std::string_view text, Level& out)
{
    if (text == "trace") { out = Level::Trace; return true; }
    if (text == "debug") { out = Level::Debug; return true; }
    if (text == "info") { out = Level::Info; return true; }
    if (text == "warn") { out = Level::Warn; return true; }
    if (text == "error") { out = Level::Error; return true; }
    return false;
}

void open_file(const std::string& path)
{
    std::lock_guard lock(g_mutex);
    g_file.open(path, std::ios::out | std::ios::trunc);
}

void close_file()
{
    std::lock_guard lock(g_mutex);
    g_file.close();
}

void set_listener(std::function<void(std::string_view)> listener)
{
    g_listener = std::move(listener);
    g_listening = std::this_thread::get_id();
}

void write(Level level, std::string_view message)
{
    if (g_listening == std::this_thread::get_id() && g_listener) g_listener(message);
    if (level < g_level) {
        return;
    }

    const auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    const std::string line = std::format("{:%H:%M:%S} [{}] {}\n", now, level_name(level), message);

    std::lock_guard lock(g_mutex);
    std::fputs(line.c_str(), stderr);
    if (g_file.is_open()) {
        g_file << line;
        g_file.flush();
    }
#ifdef _WIN32
    OutputDebugStringA(line.c_str());
#endif
}

} // namespace genie::log
