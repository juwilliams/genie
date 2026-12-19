#include "test_framework.h"

#include "content/ambience.h"
#include "content/audio.h"

#include <cmath>
#include <string>
#include <vector>

using namespace genie;

namespace {
std::vector<uint8_t> bytes(const std::string& s) { return {s.begin(), s.end()}; }
bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }
} // namespace

TEST_CASE("ambience curves hold their ends and interpolate between points")
{
    const auto c = AmbienceCurve::parse("0.0,1.0,0.24,1.0,0.25,0.0,0.78,0.0,0.79,1.0");
    CHECK(c.points.size() == 5);
    CHECK(near(c(-1.0f), 1.0f));
    CHECK(near(c(0.1f), 1.0f));
    CHECK(near(c(0.5f), 0.0f));
    CHECK(near(c(0.245f), 0.5f));
    CHECK(near(c(2.0f), 1.0f));
    CHECK(AmbienceCurve::parse("0,1,2").empty());   // odd count
    CHECK(AmbienceCurve::parse("bare,leath").empty());
    const auto dotted = AmbienceCurve::parse("0,0.25,.7,1"); // the game writes ".7"
    CHECK(dotted.points.size() == 2);
    CHECK(near(dotted(0.35f), 0.625f));
}

TEST_CASE("ambience scores read their header, cells and exclusions")
{
    const std::string text =
        "version 7\t\t\n"
        "#\tvol\tpri\tmin\tmax\trows\tcols\ttempo\tBPB\tSelX\tSelY\tQuanX\tQuanY\tDifX\tDifY\n"
        "\t705\t0\t1\t2\t2\t3\t92\t5\t2\t1\t2\t2\t0\t0\n"
        "#\tvol\trand?\tLR\tFB\trand?\tfin\tfout\tdly\trand?\tloop\tloop?\tquant\tprob\tpitchL\tpitchH\tfast?\tgroupID\tstereo?\tfilename\t\texclusion cells\n"
        "\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\tNONE\n"
        "\t862\t1\t512\t512\t1\t0\t0\t4\t1\t8\t0\t0\t9\t-3\t2\t0\t0\t0\tfrog9.xa\t(0,1)\t\"(2,1)\"\n"
        "\t1024\t0\t0\t512\t0\t0\t0\t0\t0\t8\t0\t0\t10\t0\t0\t0\t0\t0\tnbird1.xa\n";
    std::string error;
    const auto s = AmbienceScore::parse(bytes(text), error);
    CHECK(s.has_value());
    if (!s) return;
    CHECK(near(s->volume, 705 / 1024.0f));
    CHECK(s->min_playing == 1);
    CHECK(s->max_playing == 2);
    CHECK(s->rows == 2);
    CHECK(s->columns == 3);
    CHECK(s->cells.size() == 6); // padded to the whole grid
    CHECK(near(s->tempo, 92));
    CHECK(s->beats_per_bar == 5);
    CHECK(s->window_columns == 2);
    CHECK(s->window_rows == 1);
    CHECK(s->cell(0, 0)->clip.empty());
    const auto* frog = s->cell(1, 0);
    CHECK(frog->clip == "frog9");
    CHECK(frog->probability == 9);
    CHECK(frog->pitch_low == -3);
    CHECK(frog->pitch_high == 2);
    CHECK(frog->random_pan);
    CHECK(frog->random_delay);
    CHECK(near(frog->delay_beats, 4));
    CHECK(frog->exclusions.size() == 2);
    CHECK(frog->exclusions[1] == std::pair(2, 1));
    const auto* bird = s->cell(2, 0);
    CHECK(bird->clip == "nbird1");
    CHECK(near(bird->pan, -1.0f));
    CHECK(near(bird->volume, 1.0f));
    CHECK(s->cell(3, 0) == nullptr);
    CHECK(!AmbienceScore::parse(bytes("<?xml"), error).has_value());
}

TEST_CASE("ambience layers pair primitives with their curves")
{
    const std::string xml =
        "<?xml version=\"1.0\"?>\r\n<cGZPropertySetString>\r\n"
        "   <AnyString  key=\"Name\" type=\"0x0b8bea18\">LotNightLoop</AnyString>\r\n"
        "   <AnyString  key=\"ANDPartitionPrimitiveIds\" type=\"0x0b8bea18\">isflora</AnyString>\r\n"
        "   <AnyString  key=\"NOTPartitionPrimitiveIds\" type=\"0x0b8bea18\">isinside</AnyString>\r\n"
        "   <AnyString  key=\"EnabledPrimitiveIds\" type=\"0x0b8bea18\">islot,lightofday,curveisnight</AnyString>\r\n"
        "   <AnyString  key=\"curveisnight\" type=\"0x0b8bea18\">0.0,1.0,0.24,1.0,0.25,0.0,0.78,0.0,0.79,1.0</AnyString>\r\n"
        "   <AnyUint32  key=\"FreshnessGroupId\" type=\"0xeb61e4f7\">0x2c3f70d8</AnyUint32>\r\n"
        "   <AnyString  key=\"FreshnessScoreName\" type=\"0x0b8bea18\">night</AnyString>\r\n"
        "   <AnyString  key=\"FreshnessVolumePrimitives\" type=\"0x0b8bea18\">outsideness</AnyString>\r\n"
        "   <AnyFloat32 key=\"LoopMinDistance\" type=\"0xabc78708\">5</AnyFloat32> \r\n"
        "   <AnyString  key=\"AmbientLoopName\" type=\"0x0b8bea18\">nite_lp</AnyString>\r\n"
        "   <AnyString  key=\"LoopVolumePrimitives\" type=\"0x0b8bea18\">outsideness,outsidenesscurve,zoom,zoomcurve</AnyString>\r\n"
        "   <AnyString  key=\"outsidenesscurve\" type=\"0x0b8bea18\">0,0.2,1,1</AnyString>\r\n"
        "   <AnyString  key=\"zoomcurve\" type=\"0x0b8bea18\">0,0.4,1,1</AnyString>\r\n"
        "   <AnyString  key=\"LoopSpatialMode\" type=\"0x0b8bea18\">2d</AnyString>\r\n"
        "   <AnyFloat32 key=\"LoopVolumeLerpSteps\" type=\"0xabc78708\">100</AnyFloat32>>\r\n"
        "</cGZPropertySetString>\r\n";
    std::string error;
    const auto l = AmbienceLayer::parse("lotnightloop", bytes(xml), error);
    CHECK(l.has_value());
    if (!l) return;
    CHECK(l->name == "LotNightLoop");
    CHECK(l->enabled.size() == 2);
    CHECK(l->enabled[0].primitive == "islot");
    CHECK(l->enabled[1].primitive == "lightofday");
    CHECK(l->enabled[1].curve == "curveisnight");
    CHECK(l->and_partitions == std::vector<std::string>{"isflora"});
    CHECK(l->not_partitions == std::vector<std::string>{"isinside"});
    CHECK(l->score_group == 0x2C3F70D8u);
    CHECK(l->score_name == "night");
    CHECK(l->score_volume.size() == 1);
    CHECK(l->score_volume[0].curve.empty());
    CHECK(l->loop_name == "nite_lp");
    CHECK(l->loop_volume.size() == 2);
    CHECK(l->loop_volume[1].primitive == "zoom");
    CHECK(l->loop_volume[1].curve == "zoomcurve");
    CHECK(l->loop_2d);
    CHECK(near(l->loop_lerp_steps, 100));
    CHECK(near(l->curves.at("curveisnight")(0.5f), 0.0f));
}

TEST_CASE("a sound track names the event whose clips it plays")
{
    const std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<cGZPropertySetUint32>\n"
        "  <AnyUint32 key=\"0xff099db2\" type=\"0xeb61e4f7\">29670</AnyUint32>\n"
        "  <AnyUint32 key=\"0xff3c2160\" type=\"0xeb61e4f7\">4284577125</AnyUint32>\n"
        "</cGZPropertySetUint32>\n";
    const auto e = sound_track_event(bytes(xml));
    CHECK(e.has_value());
    CHECK(e && *e == 0xFF617565u); // "water_lp"
    CHECK(!sound_track_event(bytes("<cGZPropertySetUint32></cGZPropertySetUint32>")).has_value());
}
