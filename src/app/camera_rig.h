#pragma once

#include "gfx/math.h"

namespace genie {

// The game camera, moved the way The Sims 2 moves it: every input sets where
// the camera is headed, and the camera glides there. Keyboard and edge
// scrolling speed up and slow down instead of starting and stopping at once,
// a right-drag pan keeps drifting a little after the button is let go, wheel
// zooms ease in, rotations turn smoothly, and the camera tilts down toward
// the horizon as it zooms in and up toward a top-down view as it zooms out.
class CameraRig {
public:
    // How far the camera may zoom, and the tilt it takes at each end of
    // that range (radians above the horizon) before any tilt of the player's own.
    struct Limits {
        float min_distance = 6, max_distance = 5000;
        float near_pitch = 0.45f, far_pitch = 0.95f;
        // The target stays inside this ground rectangle (view x and z); an
        // empty one (min > max) means anywhere.
        float min_x = 1, max_x = 0, min_z = 1, max_z = 0;
    };

    const gfx::OrbitCamera& camera() const { return m_camera; }
    const gfx::OrbitCamera& goal() const { return m_goal; }
    void set_limits(const Limits& limits);
    const Limits& limits() const { return m_limits; }

    // Jumps straight to `camera`, dropping any motion.
    void snap(const gfx::OrbitCamera& camera);
    // Glides to `camera` (the player's own tilt is dropped; `camera.pitch` is
    // kept as the new tilt only when `keep_pitch` is set).
    void fly_to(const gfx::OrbitCamera& camera, bool keep_pitch = false);
    // Glides the target to `target`, keeping the angle and zoom.
    void look_at(const gfx::Vec3& target);
    // Raises or lowers the target to `height` (view y), as moving between floors does.
    void set_target_height(float height);

    // Right-drag panning: the mouse moved `dx`, `dy` pixels in a window
    // `height` pixels tall. The ground follows the mouse.
    void drag_pan(float dx, float dy, float height);
    // The drag ended: what's left of its speed carries on and fades.
    void end_drag();
    // Middle-drag (or Ctrl + right-drag): turns and tilts freely.
    void drag_orbit(float dx, float dy);
    // Wheel or key zoom: positive steps zoom in.
    void zoom(float steps);
    // A quarter turn either way (the game's < and > keys and the puck's buttons).
    void rotate_quarter(int direction);
    // The game's T (straight down) and G (45 degrees) views; drops the player's tilt.
    void top_view();
    void angled_view();

    // Held keys and the mouse at the screen's edge: `right`, `forward` in
    // -1..1, `turn` in -1..1 (continuous rotation), `fast` for Shift.
    struct Drive {
        float right = 0, forward = 0, turn = 0;
        bool fast = false;
    };
    // Moves the camera for `dt` seconds.
    void update(float dt, const Drive& drive);
    // Whether the camera is still on its way somewhere.
    bool moving() const;

    // A set camera move, like the game's fly-in on opening a lot: from
    // `from` to `to` over `seconds`, easing in and out, with the player's
    // input ignored. It ends at `to`, or where it is when ended early.
    void play_shot(const gfx::OrbitCamera& from, const gfx::OrbitCamera& to, float seconds);
    void end_shot();
    bool in_shot() const { return m_shot_length > 0; }

private:
    float auto_pitch(float distance) const;
    void clamp_goal();

    gfx::OrbitCamera m_camera, m_goal;
    Limits m_limits;
    float m_tilt = 0;            // the player's tilt on top of the zoom's own
    gfx::Vec3 m_velocity;        // keyboard, edge and leftover drag motion (view units / s)
    gfx::Vec3 m_drag_velocity;   // the drag's recent speed, for its glide
    bool m_dragging = false;
    float m_drag_time = 0;       // time since the last drag movement
    gfx::OrbitCamera m_shot_from, m_shot_to;
    float m_shot_time = 0, m_shot_length = 0;
};

} // namespace genie
