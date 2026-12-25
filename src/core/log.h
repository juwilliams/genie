#pragma once

#include <format>
#include <functional>
#include <string>
#include <string_view>

namespace genie::log {

enum class Level { Trace, Debug, Info, Warn, Error };

void set_level(Level level);
Level level();
bool parse_level(std::string_view text, Level& out);

// Also mirror output to a file (in addition to stderr / the debugger).
void open_file(const std::string& path);
void close_file();

// Hears every message, whatever the level (the interaction sweep listens for
// what scripts asked for that isn't there). Set from the main thread; null: no one.
void set_listener(std::function<void(std::string_view)> listener);

void write(Level level, std::string_view message);

template <typename... Args>
void trace(std::format_string<Args...> fmt, Args&&... args) { write(Level::Trace, std::format(fmt, std::forward<Args>(args)...)); }
template <typename... Args>
void debug(std::format_string<Args...> fmt, Args&&... args) { write(Level::Debug, std::format(fmt, std::forward<Args>(args)...)); }
template <typename... Args>
void info(std::format_string<Args...> fmt, Args&&... args) { write(Level::Info, std::format(fmt, std::forward<Args>(args)...)); }
template <typename... Args>
void warn(std::format_string<Args...> fmt, Args&&... args) { write(Level::Warn, std::format(fmt, std::forward<Args>(args)...)); }
template <typename... Args>
void error(std::format_string<Args...> fmt, Args&&... args) { write(Level::Error, std::format(fmt, std::forward<Args>(args)...)); }

} // namespace genie::log
