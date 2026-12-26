#include "app/broadcasts.h"

#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iterator>
#include <map>

namespace genie {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trimmed(const std::string& s)
{
    const size_t from = s.find_first_not_of(" \t\r\n"), to = s.find_last_not_of(" \t\r\n");
    return from == std::string::npos ? std::string{} : s.substr(from, to - from + 1);
}

// A path the settings give, whatever the case of its letters on disk
// ("Games/bus/bus_Intro.movie" is Games/BUS/bus_INTRO.movie). Empty if there is none.
fs::path find(fs::path at, const std::string& path)
{
    for (const fs::path& part : fs::path(path)) {
        const std::string want = lower(part.string());
        fs::path found;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(at, ec)) {
            if (lower(e.path().filename().string()) == want) found = e.path();
        }
        if (found.empty()) return {};
        at = found;
    }
    return at;
}

std::vector<fs::path> movies_in(const fs::path& folder)
{
    std::vector<fs::path> out;
    std::error_code ec;
    if (folder.empty()) return out;
    for (const auto& e : fs::directory_iterator(folder, ec)) {
        if (lower(e.path().extension().string()) == ".movie") out.push_back(e.path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::shared_ptr<Movie> read_movie(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), {});
    std::string error;
    auto movie = Movie::parse(std::move(data), error);
    if (!movie) {
        log::warn("Movie {} can't be played: {}", path.filename().string(), error);
        return nullptr;
    }
    return std::make_shared<Movie>(std::move(*movie));
}

} // namespace

void Broadcasts::load(const fs::path& res)
{
    m_channels.clear();
    m_screens.clear();
    const fs::path movies = find(res, "Movies");
    if (movies.empty()) {
        log::info("Broadcasts: no movies in this copy of the game, so its screens stay blank");
        return;
    }
    read_settings(find(res, "UserData/Config/Broadcast.ini"), movies);
    std::error_code ec;
    if (const fs::path games = find(movies, "Games/INI"); !games.empty()) {
        for (const auto& e : fs::directory_iterator(games, ec)) {
            if (lower(e.path().extension().string()) == ".ini") read_settings(e.path(), movies);
        }
    }
    log::info("Broadcasts: {} channels and video games", m_channels.size());
}

void Broadcasts::read_settings(const fs::path& file, const fs::path& movies)
{
    std::ifstream in(file);
    std::map<std::string, std::map<std::string, std::string>> sections;
    std::string section;
    for (std::string line; std::getline(in, line);) {
        line = trimmed(line);
        if (line.empty() || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = lower(line.substr(1, line.size() - 2));
        } else if (const size_t eq = line.find('='); eq != std::string::npos) {
            sections[section][lower(trimmed(line.substr(0, eq)))] = trimmed(line.substr(eq + 1));
        }
    }
    for (const auto& [number, name] : sections["broadcasts"]) {
        const auto s = sections.find(lower(name));
        if (s == sections.end()) continue;
        const auto value = [&](const char* key) {
            const auto v = s->second.find(key);
            return v == s->second.end() ? std::string{} : v->second;
        };
        Channel c;
        c.name = lower(name);
        const fs::path folder = find(movies, value("folder"));
        c.single = !value("file").empty();
        if (c.single) {
            if (const fs::path one = folder.empty() ? fs::path{} : find(folder, value("file")); !one.empty()) c.movies = {one};
        } else {
            c.movies = movies_in(folder);
            c.commercial_every = std::atof(value("commercialinterval").c_str());
            if (c.commercial_every > 0) c.commercials = movies_in(find(movies, value("commercialfolder")));
        }
        if (c.movies.empty()) {
            log::debug("Broadcast {}: no movies", name);
            continue;
        }
        m_channels[c.name] = std::move(c);
    }
}

std::vector<std::string> Broadcasts::names() const
{
    std::vector<std::string> out;
    for (const auto& [name, c] : m_channels) out.push_back(name);
    return out;
}

bool Broadcasts::watched(const Channel& c) const
{
    return std::any_of(m_screens.begin(), m_screens.end(), [&](const auto& s) { return s.second.channel == c.name; });
}

void Broadcasts::show(int16_t screen, const std::string& name)
{
    const auto channel = m_channels.find(lower(name));
    if (channel == m_channels.end()) {
        hide(screen);
        return;
    }
    Channel& c = channel->second;
    const auto was = m_screens.find(screen);
    // The channel it's on already carries on; a video game's movie starts over.
    if (was != m_screens.end() && was->second.channel == c.name && !c.single) return;
    hide(screen);
    const bool on_air = watched(c) && c.movie && !c.single;
    Screen& s = m_screens[screen];
    s.channel = c.name;
    log::debug("Screen {} shows {}", screen, c.name);
    if (on_air) {
        play_on(screen, s, c);
    } else if (c.single && c.movie) {
        begin(c, c.movie);
    } else if (!c.loading.valid()) {
        start_next(c);
    }
}

void Broadcasts::hide(int16_t screen)
{
    const auto s = m_screens.find(screen);
    if (s == m_screens.end()) return;
    if (s->second.voice && m_out.stop_sound) m_out.stop_sound(screen, s->second.voice);
    const std::string channel = s->second.channel;
    m_screens.erase(s);
    // With nobody watching, what was on is let go.
    if (const auto c = m_channels.find(channel); c != m_channels.end() && !watched(c->second)) {
        c->second.movie.reset();
        c->second.sound.reset();
    }
}

void Broadcasts::hide_all()
{
    while (!m_screens.empty()) hide(m_screens.begin()->first);
}

std::string Broadcasts::shown_on(int16_t screen) const
{
    const auto s = m_screens.find(screen);
    return s == m_screens.end() ? std::string{} : s->second.channel;
}

void Broadcasts::start_next(Channel& c)
{
    fs::path next;
    if (!c.commercials.empty() && c.since_commercial >= c.commercial_every) {
        c.since_commercial = 0;
        next = c.commercials[std::uniform_int_distribution<size_t>(0, c.commercials.size() - 1)(m_rng)];
    } else {
        size_t i = std::uniform_int_distribution<size_t>(0, c.movies.size() - 1)(m_rng);
        if (i == c.last && c.movies.size() > 1) i = (i + 1) % c.movies.size();
        c.last = i;
        next = c.movies[i];
    }
    log::debug("Broadcast {}: {}", c.name, next.filename().string());
    // Read off the main thread: a programme is a few megabytes with half a minute of sound.
    c.loading = std::async(std::launch::async, read_movie, next);
}

void Broadcasts::play_on(int16_t id, Screen& screen, const Channel& c)
{
    if (screen.voice && m_out.stop_sound) m_out.stop_sound(id, screen.voice);
    screen.voice = c.sound && m_out.sound ? m_out.sound(id, c.sound, c.at) : 0;
}

void Broadcasts::begin(Channel& c, std::shared_ptr<Movie> movie)
{
    c.movie = std::move(movie);
    c.movie->rewind();
    c.at = 0;
    c.sound = c.movie->sound().samples.empty() ? nullptr : std::shared_ptr<const PcmSound>(c.movie, &c.movie->sound());
    for (auto& [id, screen] : m_screens) {
        if (screen.channel != c.name) continue;
        play_on(id, screen, c);
        if (c.single && m_out.state) m_out.state(id, false);
    }
}

void Broadcasts::update(double dt)
{
    // (A state change may run a script that changes a screen: told after.)
    std::vector<int16_t> ended;
    for (auto& [name, c] : m_channels) {
        if (c.loading.valid() && c.loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto movie = c.loading.get();
            if (!watched(c)) continue;
            if (movie) {
                c.failed = 0;
                begin(c, std::move(movie));
            } else if (++c.failed < 5) {
                start_next(c);
            }
        }
        if (!c.movie || c.at > c.movie->seconds()) continue;
        c.at += dt;
        const size_t due = std::min(c.movie->frames(), static_cast<size_t>(c.at / c.movie->frame_seconds()) + 1);
        bool changed = false;
        while (c.movie->position() < due && c.movie->next()) changed = true;
        if (changed && m_out.picture) {
            c.movie->rgba(m_rgba);
            m_out.picture(name, m_rgba, c.movie->width(), c.movie->height());
        }
        if (c.at <= c.movie->seconds()) continue;
        // Over: a channel's next programme; a video game's stays on its last picture.
        if (c.single) {
            for (const auto& [id, screen] : m_screens) {
                if (screen.channel == name) ended.push_back(id);
            }
        } else {
            c.since_commercial += c.movie->seconds();
            start_next(c);
        }
    }
    if (m_out.state) {
        for (const int16_t id : ended) m_out.state(id, true);
    }
}

} // namespace genie
