#include "test_framework.h"

#include "app/game_clock.h"
#include "content/audio.h"
#include "content/sim.h"
#include "content/sim_animation.h"
#include "platform/audio_mixer.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace genie;

namespace {
void put32(std::vector<uint8_t>& v, size_t at, uint32_t x)
{
    for (int i = 0; i < 4; ++i) v[at + i] = static_cast<uint8_t>(x >> (8 * i));
}

// A Maxis XA header: "XA", decoded size, then a WAVEFORMATEX.
std::vector<uint8_t> xa_header(uint32_t decoded_bytes, int channels, int rate)
{
    std::vector<uint8_t> v(24, 0);
    v[0] = 'X';
    v[1] = 'A';
    put32(v, 4, decoded_bytes);
    v[8] = 1;
    v[10] = static_cast<uint8_t>(channels);
    put32(v, 12, static_cast<uint32_t>(rate));
    return v;
}
} // namespace

TEST_CASE("XA audio decodes 28 samples a block with the block's shift")
{
    // One mono block, predictor 0, shift 20-12 = 8: each nibble n gives n exactly.
    auto data = xa_header(28 * 2, 1, 22050);
    data.push_back(0x0C);
    for (int i = 0; i < 14; ++i) data.push_back(0x1F); // +1 then -1
    std::string error;
    auto pcm = decode_xa(data, error);
    CHECK(pcm.has_value());
    if (!pcm) return;
    CHECK(pcm->rate == 22050);
    CHECK(pcm->channels == 1);
    CHECK(pcm->frames() == 28);
    CHECK(pcm->samples[0] == 1);
    CHECK(pcm->samples[1] == -1);

    // Predictor 1 (240/256 of the last sample) carries a value forward.
    auto data2 = xa_header(28 * 2, 1, 22050);
    data2.push_back(0x1C);
    data2.push_back(0x70); // +7, then 0
    for (int i = 1; i < 14; ++i) data2.push_back(0x00);
    auto pcm2 = decode_xa(data2, error);
    CHECK(pcm2.has_value());
    if (!pcm2) return;
    CHECK(pcm2->samples[0] == 7);
    CHECK(pcm2->samples[1] == (7 * 240 + 0x80) >> 8);

    CHECK(!decode_xa(std::vector<uint8_t>{'R', 'I'}, error));
}

TEST_CASE("stereo XA interleaves channels and stops at the decoded size")
{
    auto data = xa_header(10 * 2 * 2, 2, 44100); // only 10 frames wanted from a 28-frame block
    data.push_back(0x0C);
    data.push_back(0x0C);
    for (int i = 0; i < 14; ++i) {
        data.push_back(0x22); // left +2
        data.push_back(0xEE); // right -2
    }
    std::string error;
    auto pcm = decode_xa(data, error);
    CHECK(pcm.has_value());
    if (!pcm) return;
    CHECK(pcm->channels == 2);
    CHECK(pcm->frames() == 10);
    CHECK(pcm->samples[0] == 2);
    CHECK(pcm->samples[1] == -2);
}

TEST_CASE("decode_audio reads 16-bit WAV and rejects text")
{
    std::vector<uint8_t> w(44, 0);
    std::memcpy(&w[0], "RIFF", 4);
    std::memcpy(&w[8], "WAVEfmt ", 8);
    put32(w, 16, 16);
    w[20] = 1;
    w[22] = 1;
    put32(w, 24, 8000);
    put32(w, 28, 16000);
    w[32] = 2;
    w[34] = 16;
    std::memcpy(&w[36], "data", 4);
    put32(w, 40, 4);
    for (uint8_t b : {0x10, 0x00, 0xF0, 0xFF}) w.push_back(b);
    put32(w, 4, static_cast<uint32_t>(w.size() - 8));
    std::string error;
    auto pcm = decode_audio(w, error);
    CHECK(pcm.has_value());
    if (pcm) {
        CHECK(pcm->rate == 8000);
        CHECK(pcm->frames() == 2);
        CHECK(pcm->samples[0] == 16);
        CHECK(pcm->samples[1] == -16);
    }
    const std::string text = "version 7\n";
    CHECK(!decode_audio(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()), error));
}

TEST_CASE("decode_audio reads the Sims' voices, Speex in SPX1")
{
    // Two frames with nothing said in any of their three bands (32 kHz),
    // the second filled up past the clip's end.
    std::vector<uint8_t> spx(15, 0);
    std::memcpy(&spx[0], "SPX1", 4);
    spx[4] = 1;
    put32(spx, 5, 1000 * 2);
    put32(spx, 9, 2);
    spx[13] = 0x80; // 640 samples a frame
    spx[14] = 0x02;
    for (int i = 0; i < 2; ++i) spx.insert(spx.end(), {2, 0x04, 0x40});
    std::string error;
    const auto pcm = decode_audio(spx, error);
    CHECK(pcm.has_value());
    if (pcm) {
        CHECK(pcm->rate == 32000);
        CHECK(pcm->channels == 1);
        CHECK(pcm->frames() == 1000);
    }
    // Cut short in its first frame, or with a mode there isn't, it is refused.
    CHECK(!decode_audio(std::span(spx).first(17), error).has_value());
    put32(spx, 9, 7);
    CHECK(!decode_audio(spx, error).has_value());
}

TEST_CASE("a hit list names each clip's 64-bit instance")
{
    std::vector<uint8_t> d(8 + 16, 0);
    put32(d, 0, 0x38);
    put32(d, 4, 2);
    put32(d, 8, 0xFF001122);
    put32(d, 12, 0x01020304);
    put32(d, 16, 0xFF003344);
    put32(d, 20, 0);
    std::string error;
    auto list = parse_hit_list(d, error);
    CHECK(list.has_value());
    if (!list) return;
    CHECK(list->size() == 2);
    CHECK((*list)[0].first == 0xFF001122u);
    CHECK((*list)[0].second == 0x01020304u);
    CHECK((*list)[1].first == 0xFF003344u);
    d.resize(12);
    CHECK(!parse_hit_list(d, error));
}

TEST_CASE("the mixer resamples, pans, ends one-shot sounds and loops music")
{
    AudioMixer mixer; // not opened: mix() is driven by hand
    mixer.set_master_volume(1.0f);
    mixer.set_bus_volume(AudioMixer::Bus::Effects, 1.0f);
    auto tone = std::make_shared<PcmSound>();
    tone->rate = 22050; // half the output rate: each source frame lasts two output frames
    tone->channels = 1;
    tone->samples = {8000, 8000, 8000, 8000};
    const int id = mixer.play(tone, AudioMixer::Bus::Effects, 1.0f, false, -1.0f);
    CHECK(id != 0);
    CHECK(mixer.playing(id));
    int16_t out[32] = {};
    mixer.mix(out, 4);
    CHECK(out[0] > 9000);  // hard left (constant-power pan boosts by sqrt 2)
    CHECK(std::abs(out[1]) < 5); // nothing on the right
    mixer.mix(out, 16);
    CHECK(!mixer.playing(id)); // 4 frames at half rate = 8 output frames, so it's done
    CHECK(mixer.active_voices() == 0);

    auto music = std::make_shared<PcmSound>(*tone);
    music->rate = AudioMixer::kRate;
    mixer.play_music(music, true, 0.0f);
    const int m = mixer.music_id();
    CHECK(m != 0);
    mixer.mix(out, 16);
    CHECK(mixer.playing(m)); // looping keeps it going
    mixer.stop_music(0.0f);
    mixer.mix(out, 4);
    CHECK(mixer.active_voices() == 0);
    CHECK(mixer.music_id() == 0);
}

TEST_CASE("many loud voices are limited, not wrapped")
{
    AudioMixer mixer;
    mixer.set_master_volume(1.0f);
    mixer.set_bus_volume(AudioMixer::Bus::Effects, 1.0f);
    auto loud = std::make_shared<PcmSound>();
    loud->rate = AudioMixer::kRate;
    loud->channels = 2;
    loud->samples.assign(64, 30000);
    for (int i = 0; i < 6; ++i) mixer.play(loud, AudioMixer::Bus::Effects);
    int16_t out[16] = {};
    mixer.mix(out, 8);
    for (int16_t s : out) CHECK(s > 25000);
}

TEST_CASE("the control panel clock shows the weekday and rolls over at midnight")
{
    GameClock clock(23 * 60 + 59);
    CHECK(clock.panel_text() == "Mon 11:59 pm");
    clock.skip_hours(1.0 / 60.0 * 2);
    CHECK(clock.day() == 1);
    CHECK(clock.panel_text() == "Tue 12:01 am");
    clock.skip_hours(24 * 6);
    CHECK(clock.panel_text() == "Mon 12:01 am");
}

TEST_CASE("animation events: their times, types and the sounds they name")
{
    std::vector<uint8_t> d(40, 0xAB); // whatever comes before
    auto record = [&](uint16_t tick, uint16_t type, uint16_t length) {
        for (int k = 0; k < 2; ++k) {
            if (k == 1) {
                for (uint16_t x : {tick, type, length}) {
                    d.push_back(static_cast<uint8_t>(x));
                    d.push_back(static_cast<uint8_t>(x >> 8));
                }
            }
            for (uint8_t b : {0xF0, 0x05, 0xBA, 0x11}) d.push_back(b);
        }
    };
    const std::string a = "event=300\ncomment=open", b = "sound_name=door_open\nsound_source=center_of_object\n";
    record(8, 1005, static_cast<uint16_t>(a.size()));
    record(400, 1014, static_cast<uint16_t>(b.size()));
    for (const std::string* t : {&a, &b}) {
        d.insert(d.end(), t->begin(), t->end());
        d.push_back(0);
    }
    const auto events = parse_animation_events(d);
    CHECK(events.size() == 2);
    if (events.size() != 2) return;
    CHECK(events[0].tick == 8);
    CHECK(events[0].type == 1005);
    CHECK(events[0].sound().empty());
    CHECK(events[0].value("event") == "300");
    CHECK(events[1].tick == 400);
    CHECK(events[1].sound() == "door_open");
    CHECK(events[1].value("sound_source") == "center_of_object");
    CHECK(parse_animation_events(std::vector<uint8_t>(64, 0)).empty());
}

TEST_CASE("an object's part follows its joint from the rest pose")
{
    // Two joints: 0 at the origin, 1 (a door's hinge) at x = 1, unanimated
    // rest poses; the animation turns the hinge a quarter turn.
    SimSkeleton skeleton;
    SimSkeleton::Bone root;
    root.name = "root";
    root.bone_id = 0;
    skeleton.bones.push_back(root);
    SimSkeleton::Bone hinge;
    hinge.name = "hinge";
    hinge.parent = 0;
    hinge.bone_id = 1;
    hinge.local.t[0] = 1;
    hinge.world.m[0][3] = 1;
    skeleton.bones.push_back(hinge);
    Animation anim;
    anim.duration_ticks = 100;
    AnimationChannel turn;
    turn.name = "hinge";
    turn.attribute = AnimationChannel::Rotation;
    turn.kind = AnimationChannel::EulerDegrees;
    turn.components = {{{0, 0}}, {{0, 0}}, {{0, 0}, {100, 90}}};
    anim.channels.push_back(turn);

    ModelMesh leaf, frame;
    leaf.vertices = {2, 0, 0, 0, 1, 0, 0, 0}; // a point one unit past the hinge
    leaf.joints = {1};
    frame.vertices = leaf.vertices; // no joints: stays put
    const auto start = object_joint_deltas(skeleton, anim, 0);
    const auto end = object_joint_deltas(skeleton, anim, 100);
    ModelMesh posed = leaf;
    pose_object_mesh(leaf, start, posed);
    CHECK(std::abs(posed.vertices[0] - 2) < 1e-4f && std::abs(posed.vertices[1]) < 1e-4f);
    pose_object_mesh(leaf, end, posed);
    // Turned about the hinge: (2,0) goes to (1, +-1) depending on the sense.
    CHECK(std::abs(posed.vertices[0] - 1) < 1e-3f);
    CHECK(std::abs(std::abs(posed.vertices[1]) - 1) < 1e-3f);
    ModelMesh still = frame;
    pose_object_mesh(frame, end, still);
    CHECK(still.vertices == frame.vertices);
}

TEST_CASE("an object's mirrored animation moves the other door and leaves the rest")
{
    // A car, a tile from its origin: sliding doors either side of its
    // middle, and a wheel. Its left door slides back and out.
    SimSkeleton skeleton;
    const auto add = [&](const char* name, float x) {
        SimSkeleton::Bone b;
        b.name = name;
        b.bone_id = static_cast<int32_t>(skeleton.bones.size());
        b.local.t[0] = x;
        b.world.m[0][3] = x;
        skeleton.bones.push_back(b);
    };
    add("root_trans", 1);
    add("l_door", 0);
    add("r_door", 2);
    add("wheel", 0);
    std::vector<SimTransform> pose;
    for (const auto& b : skeleton.bones) pose.push_back(b.world);
    pose[1].m[0][3] -= 0.1f;
    pose[1].m[1][3] -= 0.8f;
    mirror_object_pose(skeleton, Animation{}, pose);
    CHECK(std::abs(pose[0].m[0][3] - 1) < 1e-5f);
    CHECK(std::abs(pose[1].m[0][3]) < 1e-5f && std::abs(pose[1].m[1][3]) < 1e-5f);
    CHECK(std::abs(pose[2].m[0][3] - 2.1f) < 1e-5f && std::abs(pose[2].m[1][3] + 0.8f) < 1e-5f);
    CHECK(std::abs(pose[3].m[0][3]) < 1e-5f);
}

TEST_CASE("what an object's animation moves from side to side is mirrored about its middle")
{
    // A pinball resting in its lane at the right, sent up the table's left.
    SimSkeleton skeleton;
    SimSkeleton::Bone ball;
    ball.name = "ball";
    ball.world.m[0][3] = 0.22f;
    skeleton.bones.push_back(ball);
    Animation shot;
    shot.targets = {"pinball"};
    AnimationChannel way;
    way.name = "ball";
    way.attribute = AnimationChannel::Position;
    way.kind = AnimationChannel::Vector;
    way.components = {{{0, 0.22f}, {100, -0.15f}}, {{0, 0}, {100, 0.4f}}, {{0, 0}}};
    shot.channels.push_back(way);

    std::vector<SimTransform> pose{ball.world};
    pose[0].m[0][3] = -0.15f;
    pose[0].m[1][3] = 0.4f;
    mirror_object_pose(skeleton, shot, pose);
    CHECK(std::abs(pose[0].m[0][3] - 0.15f) < 1e-5f); // 0.59, outside the machine, from where it rests
    CHECK(std::abs(pose[0].m[1][3] - 0.4f) < 1e-5f);
}

TEST_CASE("audio quality caps how many sounds play at once")
{
    AudioMixer mixer;
    auto clip = std::make_shared<PcmSound>();
    clip->rate = AudioMixer::kRate;
    clip->channels = 1;
    clip->samples.assign(1000, 1000);
    mixer.set_quality(1);
    CHECK(mixer.quality() == 1);
    int started = 0;
    for (int i = 0; i < 40; ++i) started += mixer.play(clip, AudioMixer::Bus::Effects) != 0;
    CHECK(started == AudioMixer::voice_limit(1));
    // Music and ambience aren't counted.
    CHECK(mixer.play(clip, AudioMixer::Bus::Ambience) != 0);
    CHECK(mixer.play(clip, AudioMixer::Bus::Music) != 0);
    mixer.set_quality(3);
    CHECK(mixer.play(clip, AudioMixer::Bus::Effects) != 0);
    mixer.set_quality(9);
    CHECK(mixer.quality() == 3);
}
