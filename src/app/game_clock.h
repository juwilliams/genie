#pragma once

#include <cmath>
#include <format>
#include <string>

namespace genie {

// The game's time of day. At speed 1 a game minute passes each real second,
// as in the game; speeds 2 and 3 run faster, and 0 is paused.
class GameClock {
public:
    static constexpr double kMinutesPerSecond[4] = {0, 1, 3, 8};

    explicit GameClock(double minutes = 9 * 60) : m_minutes(minutes) {}

    // Advances by `dt` real seconds; returns how many seconds of Sim time
    // passed (dt scaled by the speed), for moving and animating Sims.
    double advance(double dt)
    {
        add_minutes(dt * kMinutesPerSecond[m_speed]);
        return dt * sim_rate();
    }
    void skip_hours(double hours) { add_minutes(hours * 60.0); }

    void set_speed(int speed) { m_speed = speed < 0 ? 0 : speed > 3 ? 3 : speed; }
    int speed() const { return m_speed; }
    // How fast Sims move compared with normal speed.
    double sim_rate() const { return m_speed == 0 ? 0.0 : m_speed == 1 ? 1.0 : m_speed == 2 ? 2.0 : 3.0; }

    double minutes() const { return m_minutes; } // since midnight
    // Days passed since the lot opened; the first is a Monday.
    int day() const { return m_day; }
    // "Mon", "Tue", ...
    const char* weekday() const
    {
        static const char* kDays[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
        return kDays[m_day % 7];
    }
    // As the game's control panel shows it: "Mon 9:05 am".
    std::string panel_text() const
    {
        const int total = static_cast<int>(m_minutes);
        const int h = total / 60, m = total % 60;
        return std::format("{} {}:{:02} {}", weekday(), h % 12 == 0 ? 12 : h % 12, m, h < 12 ? "am" : "pm");
    }
    float hour() const { return static_cast<float>(m_minutes / 60.0); }

    // "9:05 AM".
    std::string text() const
    {
        const int total = static_cast<int>(m_minutes);
        const int h = total / 60, m = total % 60;
        return std::format("{}:{:02} {}", h % 12 == 0 ? 12 : h % 12, m, h < 12 ? "AM" : "PM");
    }

private:
    void add_minutes(double minutes)
    {
        m_minutes += minutes;
        while (m_minutes >= 24.0 * 60.0) {
            m_minutes -= 24.0 * 60.0;
            ++m_day;
        }
    }
    double m_minutes;
    int m_day = 0;
    int m_speed = 1;
};

} // namespace genie
