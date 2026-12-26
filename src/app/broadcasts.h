#pragma once

#include "content/movie.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace genie {

// What the game's screens show: TV channels, video games and the pictures
// between them. The game names each in its settings (Broadcast.ini, and one
// file for each video game): a TV channel has a folder of programmes, with a
// commercial about every minute; a game's or a single one is one movie. A
// script puts one on a screen as the screen's material, by that name.
//
// Every screen on a channel shows the same picture, as the pictures are drawn
// into one texture for the channel.
class Broadcasts {
public:
    // How the pictures and sounds get out.
    struct Out {
        std::function<void(const std::string& channel, const std::vector<uint8_t>& rgba, int width, int height)> picture;
        // Plays a movie's sound from `from` seconds in, for a screen; returns the voice, or 0.
        std::function<int(int16_t screen, std::shared_ptr<const PcmSound> sound, double from)> sound;
        std::function<void(int16_t screen, int voice)> stop_sound;
        // A screen's movie began (false) or got to its end (true): only for
        // those a script waits for (a video game's), not a TV channel's.
        std::function<void(int16_t screen, bool ended)> state;
    };

    // Reads the settings; `res` is the game's TSData/Res folder.
    void load(const std::filesystem::path& res);
    void set_out(Out out) { m_out = std::move(out); }
    size_t size() const { return m_channels.size(); }
    bool has(const std::string& channel) const { return m_channels.contains(channel); }
    std::vector<std::string> names() const;

    // Puts a channel on a screen (whatever was on it before goes), or turns the screen off.
    void show(int16_t screen, const std::string& channel);
    void hide(int16_t screen);
    void hide_all();
    // Which channel a screen shows, empty for none.
    std::string shown_on(int16_t screen) const;
    bool any() const { return !m_screens.empty(); }

    // Once a frame.
    void update(double dt);

private:
    struct Channel {
        std::string name;
        std::vector<std::filesystem::path> movies, commercials;
        double commercial_every = 0; // seconds, 0 for never
        bool single = false;         // one movie a script waits for
        // Now playing.
        std::shared_ptr<Movie> movie;
        std::shared_ptr<const PcmSound> sound;
        std::future<std::shared_ptr<Movie>> loading;
        double at = 0;               // seconds into it
        double since_commercial = 0; // seconds of programmes since the last
        size_t last = SIZE_MAX;      // the programme shown last, not shown twice in a row
        int failed = 0;              // movies in a row that couldn't be read
    };
    struct Screen {
        std::string channel;
        int voice = 0;
    };
    void read_settings(const std::filesystem::path& file, const std::filesystem::path& movies);
    void start_next(Channel& c);
    void begin(Channel& c, std::shared_ptr<Movie> movie);
    void play_on(int16_t id, Screen& screen, const Channel& c);
    bool watched(const Channel& c) const;

    Out m_out;
    std::unordered_map<std::string, Channel> m_channels; // by lowercase name
    std::unordered_map<int16_t, Screen> m_screens;
    std::vector<uint8_t> m_rgba;
    std::mt19937 m_rng{std::random_device{}()};
};

} // namespace genie
