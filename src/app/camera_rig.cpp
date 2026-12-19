#include "app/camera_rig.h"

#include <algorithm>
#include <cmath>

namespace genie {

namespace {

constexpr float kQuarterTurn = 1.57079633f;
constexpr float kMinPitch = 0.12f, kMaxPitch = 1.52f;

// The fraction of the way to close in `dt` seconds when closing in at `rate` per second.
float approach(float rate, float dt) { return 1.0f - std::exp(-rate * dt); }

gfx::Vec3 ground_right(float yaw) { return {std::cos(yaw), 0, -std::sin(yaw)}; }
gfx::Vec3 ground_forward(float yaw) { return {-std::sin(yaw), 0, -std::cos(yaw)}; }

} // namespace

void CameraRig::set_limits(const Limits& limits)
{
    m_limits = limits;
    clamp_goal();
}

void CameraRig::snap(const gfx::OrbitCamera& camera)
{
    m_camera = m_goal = camera;
    m_tilt = camera.pitch - auto_pitch(camera.distance);
    m_velocity = m_drag_velocity = {};
    clamp_goal();
    m_camera = m_goal;
}

void CameraRig::fly_to(const gfx::OrbitCamera& camera, bool keep_pitch)
{
    // Turn the short way round to the new heading.
    const float yaw = m_camera.yaw + std::remainder(camera.yaw - m_camera.yaw, 6.28318531f);
    m_goal = camera;
    m_goal.yaw = yaw;
    m_tilt = keep_pitch ? camera.pitch - auto_pitch(camera.distance) : 0.0f;
    m_velocity = m_drag_velocity = {};
    clamp_goal();
}

void CameraRig::look_at(const gfx::Vec3& target)
{
    m_goal.target = target;
    m_velocity = {};
    clamp_goal();
}

void CameraRig::set_target_height(float height) { m_goal.target.y = height; }

void CameraRig::drag_pan(float dx, float dy, float height)
{
    if (height <= 0) return;
    // World units per pixel at the target; ground seen at a slant moves
    // further per pixel the flatter the view.
    const float per_pixel = 2.0f * m_camera.distance * std::tan(m_camera.fovy / 2) / height;
    const float slant = std::max(0.35f, std::sin(m_camera.pitch));
    const gfx::Vec3 move = ground_right(m_goal.yaw) * (-dx * per_pixel) + ground_forward(m_goal.yaw) * (dy * per_pixel / slant);
    m_goal.target = m_goal.target + move;
    clamp_goal();
    const float dt = std::max(m_drag_time, 1.0f / 240.0f);
    const gfx::Vec3 speed = move * (1.0f / dt);
    m_drag_velocity = m_dragging ? m_drag_velocity * 0.5f + speed * 0.5f : speed;
    m_dragging = true;
    m_drag_time = 0;
    m_velocity = {};
}

void CameraRig::end_drag()
{
    if (!m_dragging) return;
    m_dragging = false;
    // A flick keeps going; a drag that had come to rest doesn't.
    if (m_drag_time < 0.08f) {
        m_velocity = m_drag_velocity;
        const float cap = m_goal.distance * 3.0f;
        const float s = std::sqrt(gfx::dot(m_velocity, m_velocity));
        if (s > cap) m_velocity = m_velocity * (cap / s);
    }
    m_drag_velocity = {};
}

void CameraRig::drag_orbit(float dx, float dy)
{
    m_goal.yaw -= dx * 0.006f;
    m_tilt += dy * 0.005f;
    const float pitch = auto_pitch(m_goal.distance);
    m_tilt = std::clamp(m_tilt, kMinPitch - pitch, kMaxPitch - pitch);
}

void CameraRig::zoom(float steps)
{
    m_goal.distance *= std::pow(0.85f, steps);
    clamp_goal();
}

void CameraRig::rotate_quarter(int direction)
{
    // Settle on the diagonals, as the game's four views do.
    const float offset = kQuarterTurn / 2;
    const float step = std::round((m_goal.yaw - offset) / kQuarterTurn);
    float yaw = (step + static_cast<float>(direction)) * kQuarterTurn + offset;
    // From a free angle, the first press goes to the nearest diagonal that way.
    if (direction > 0 && yaw - m_goal.yaw > kQuarterTurn * 1.01f) yaw -= kQuarterTurn;
    if (direction < 0 && m_goal.yaw - yaw > kQuarterTurn * 1.01f) yaw += kQuarterTurn;
    m_goal.yaw = yaw;
}

void CameraRig::top_view() { m_tilt = 1.45f - auto_pitch(m_goal.distance); }

void CameraRig::angled_view() { m_tilt = 0.785f - auto_pitch(m_goal.distance); }

void CameraRig::play_shot(const gfx::OrbitCamera& from, const gfx::OrbitCamera& to, float seconds)
{
    m_shot_from = from;
    m_shot_to = to;
    m_shot_to.yaw = from.yaw + std::remainder(to.yaw - from.yaw, 6.28318531f); // the short way round
    m_shot_time = 0;
    m_shot_length = std::max(seconds, 0.01f);
    m_camera = m_goal = from;
    m_velocity = m_drag_velocity = {};
    m_dragging = false;
}

void CameraRig::end_shot()
{
    if (!in_shot()) return;
    m_shot_length = 0;
    // Carry on from where the shot is; the player's tilt is what it has there.
    m_goal = m_camera;
    m_tilt = m_camera.pitch - auto_pitch(m_camera.distance);
}

void CameraRig::update(float dt, const Drive& drive)
{
    if (dt <= 0) return;
    dt = std::min(dt, 0.1f);

    if (in_shot()) {
        m_shot_time += dt;
        float t = std::clamp(m_shot_time / m_shot_length, 0.0f, 1.0f);
        t = t * t * (3 - 2 * t);
        const gfx::OrbitCamera& a = m_shot_from;
        const gfx::OrbitCamera& b = m_shot_to;
        m_camera.target = a.target + (b.target - a.target) * t;
        m_camera.yaw = a.yaw + (b.yaw - a.yaw) * t;
        m_camera.pitch = a.pitch + (b.pitch - a.pitch) * t;
        m_camera.distance = std::exp(std::log(a.distance) + (std::log(b.distance) - std::log(a.distance)) * t);
        m_camera.fovy = b.fovy;
        m_goal = m_camera;
        if (m_shot_time >= m_shot_length) end_shot();
        return;
    }

    // Held keys and the screen's edge: speed builds up and dies away.
    gfx::Vec3 wanted = ground_right(m_goal.yaw) * drive.right + ground_forward(m_goal.yaw) * drive.forward;
    const bool driving = drive.right != 0 || drive.forward != 0;
    if (driving) wanted = wanted * (m_goal.distance * 0.9f * (drive.fast ? 2.5f : 1.0f));
    if (driving) m_velocity = m_velocity + (wanted - m_velocity) * approach(7.0f, dt);
    else m_velocity = m_velocity * (1.0f - approach(m_dragging ? 30.0f : 4.5f, dt));
    if (gfx::dot(m_velocity, m_velocity) < 1e-6f) m_velocity = {};
    m_goal.target = m_goal.target + m_velocity * dt;
    if (drive.turn != 0) m_goal.yaw += drive.turn * 1.6f * dt;

    if (m_dragging) {
        m_drag_time += dt;
        if (m_drag_time > 0.06f) m_drag_velocity = m_drag_velocity * (1.0f - approach(20.0f, dt));
    }
    clamp_goal();
    m_goal.pitch = std::clamp(auto_pitch(m_goal.distance) + m_tilt, kMinPitch, kMaxPitch);

    // The camera glides after its goal.
    const float kp = approach(14.0f, dt), kr = approach(9.0f, dt), kz = approach(10.0f, dt);
    m_camera.target = m_camera.target + (m_goal.target - m_camera.target) * kp;
    m_camera.yaw += (m_goal.yaw - m_camera.yaw) * kr;
    m_camera.pitch += (m_goal.pitch - m_camera.pitch) * kr;
    // Zoom eases on a log scale so it feels even near and far.
    m_camera.distance = std::exp(std::log(m_camera.distance) + (std::log(m_goal.distance) - std::log(m_camera.distance)) * kz);
    m_camera.fovy = m_goal.fovy;
}

bool CameraRig::moving() const
{
    const gfx::Vec3 d = m_camera.target - m_goal.target;
    return gfx::dot(d, d) > 1e-4f || std::fabs(m_camera.yaw - m_goal.yaw) > 1e-3f || std::fabs(m_camera.pitch - m_goal.pitch) > 1e-3f ||
        std::fabs(m_camera.distance - m_goal.distance) > m_goal.distance * 1e-3f || gfx::dot(m_velocity, m_velocity) > 0;
}

float CameraRig::auto_pitch(float distance) const
{
    const float lo = std::max(m_limits.min_distance, 0.01f), hi = std::max(m_limits.max_distance, lo * 1.01f);
    float t = std::log(std::max(distance, lo) / lo) / std::log(hi / lo);
    t = std::clamp(t, 0.0f, 1.0f);
    t = t * t * (3 - 2 * t);
    return m_limits.near_pitch + (m_limits.far_pitch - m_limits.near_pitch) * t;
}

void CameraRig::clamp_goal()
{
    m_goal.distance = std::clamp(m_goal.distance, m_limits.min_distance, m_limits.max_distance);
    if (m_limits.min_x <= m_limits.max_x) {
        const float x = std::clamp(m_goal.target.x, m_limits.min_x, m_limits.max_x);
        if (x != m_goal.target.x) m_velocity.x = 0;
        m_goal.target.x = x;
    }
    if (m_limits.min_z <= m_limits.max_z) {
        const float z = std::clamp(m_goal.target.z, m_limits.min_z, m_limits.max_z);
        if (z != m_goal.target.z) m_velocity.z = 0;
        m_goal.target.z = z;
    }
}

} // namespace genie
