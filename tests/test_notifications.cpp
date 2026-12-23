#include "test_framework.h"

#include "app/notification_tray.h"
#include "content/resource_index.h"

#include <string>

using namespace genie;

namespace {

// The parts of the game's notification layout the tray reads, at the game's
// sizes (a stand-in written for the test: no game data).
constexpr const char* kLayout = R"(
<LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect id=0xa0000000 area=(40,60,311,130) caption="Sim Notification" >
<CHILDREN>
   <LEGACY clsid=GZWinBMP iid=IGZWinBMP id=0x00001000 area=(0,10,271,70) image={499db772,a9400135} edgeimage=yes >
   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00002000 area=(241,20,261,40) image={499db772,ef990030} >
   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00003000 area=(7,0,71,64) >
   <LEGACY clsid=GZWinBMP iid=IGZWinBMP id=0x00004000 area=(66,12,240,64) image={499db772,a9400125} edgeimage=yes >
   <LEGACY clsid=GZWinBMP iid=IGZWinBMP id=0x00005000 area=(53,40,67,54) image={499db772,a9400130} >
   <LEGACY clsid=GZWinText iid=IGZWinText id=0x00006001 area=(66,13,237,57) font=BuildBuyModeBodyText forecolor=(57,59,125) gutters=(2,2) >
   <LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect id=0x0000a000 area=(0,-4,0,-4) caption="Constants Table" >
   <CHILDREN>
      <LEGACY clsid=GZWinText iid=IGZWinText area=(0,0,0,0) caption="kMaxWidth=350" >
   </CHILDREN>
</CHILDREN>
<LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect id=0xb0000000 area=(40,162,311,222) caption="System Notification" >
<CHILDREN>
   <LEGACY clsid=GZWinBMP iid=IGZWinBMP id=0x00001000 area=(0,0,271,60) image={499db772,a9400135} edgeimage=yes >
   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00002000 area=(241,10,261,30) image={499db772,ef990030} >
   <LEGACY clsid=GZWinBMP iid=IGZWinBMP id=0x00007000 area=(8,5,56,53) image={499db772,a9400145} >
   <LEGACY clsid=GZWinBMP iid=IGZWinBMP id=0x00004000 area=(55,2,240,54) image={499db772,a9400115} edgeimage=yes >
   <LEGACY clsid=GZWinBMP iid=IGZWinBMP id=0x00005000 area=(40,30,56,44) image={499db772,a9400120} >
   <LEGACY clsid=GZWinText iid=IGZWinText id=0x00006001 area=(59,5,230,49) font=BuildBuyModeBodyText forecolor=(57,59,125) gutters=(2,2) >
   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=0x00003000 area=(189,2,237,50) >
</CHILDREN>
)";

constexpr const char* kConstants = R"(
<LEGACY clsid=GZWinFlatRect iid=IGZWinFlatRect id=0x00005000 area=(0,0,0,0) caption="Constants Table" >
<CHILDREN>
   <LEGACY clsid=GZWinText iid=IGZWinText area=(0,0,0,0) caption="kTopOffset=8" >
   <LEGACY clsid=GZWinText iid=IGZWinText area=(0,0,0,0) caption="kRightOffset=10" >
   <LEGACY clsid=GZWinText iid=IGZWinText area=(0,0,0,0) caption="kNotificationMargin=3" >
</CHILDREN>
)";

struct Tray {
    ResourceIndex resources;
    double t = 100;
    NotificationTray tray{nullptr, resources, nullptr, nullptr, 1};
    Tray()
    {
        std::string error;
        CHECK(tray.load_text(kLayout, kConstants, error));
        tray.set_clock([this] { return t; });
    }
    void at(double time)
    {
        t = time;
        tray.step(t, 1280, 720);
    }
    int push(Notice::Style style, std::string text, double timeout = 0)
    {
        Notice n;
        n.style = style;
        n.text = std::move(text);
        n.timeout = timeout;
        return tray.push(n);
    }
};

} // namespace

TEST_CASE("Notification tray: the game's spacing from its constants table")
{
    Tray t;
    CHECK(t.tray.loaded());
    CHECK(t.tray.top_offset() == 8);
    CHECK(t.tray.right_offset() == 10);
    CHECK(t.tray.margin() == 3);
}

TEST_CASE("Notification tray: the newest goes on top and the rest slide down")
{
    Tray t;
    const int first = t.push(Notice::Style::System, "Some visitors have arrived.");
    t.at(100);
    auto b = t.tray.boxes();
    CHECK(b.size() == 1);
    // It starts off the right edge and eases in.
    CHECK(b[0].x >= 1280 - 10 - 1);
    t.at(102);
    b = t.tray.boxes();
    CHECK(b[0].x == 1280 - 10 - 271);
    CHECK(b[0].y == 8);

    const int second = t.push(Notice::Style::Sim, "Okay, I'll be right over!");
    t.at(102.001);
    t.at(103);
    b = t.tray.boxes();
    CHECK(b.size() == 2);
    CHECK(b[0].id == second);
    CHECK(b[1].id == first);
    CHECK(b[0].y == 8);
    CHECK(b[1].y == 8 + 70 + 3); // below the Sim notification (70 tall) and the margin
    CHECK(b[0].x == 1280 - 10 - 271);

    // The new one waits for the others to make room before it comes in.
    const int third = t.push(Notice::Style::System, "Third.");
    t.at(103.0);
    t.at(103.1);
    b = t.tray.boxes();
    CHECK(b[0].id == third);
    CHECK(b[0].x > 1280 - 10); // still off screen
    CHECK(b[1].y > 8 && b[1].y < 8 + 60 + 3); // sliding down
    t.at(104);
    b = t.tray.boxes();
    CHECK(b[1].y == 8 + 60 + 3);
    CHECK(b[2].y == 8 + 60 + 3 + 70 + 3);
}

TEST_CASE("Notification tray: closing one slides the ones below it up")
{
    Tray t;
    const int a = t.push(Notice::Style::System, "A");
    t.at(100);
    const int b = t.push(Notice::Style::System, "B");
    t.at(100.01);
    const int c = t.push(Notice::Style::System, "C");
    t.at(100.02);
    t.at(102);
    CHECK(t.tray.size() == 3);
    t.tray.close(b);
    t.at(102.01);
    t.at(103);
    auto boxes = t.tray.boxes();
    CHECK(boxes.size() == 2);
    CHECK(boxes[0].id == c);
    CHECK(boxes[1].id == a);
    CHECK(boxes[1].y == 8 + 60 + 3);
}

TEST_CASE("Notification tray: timeouts, script ids and a full tray")
{
    Tray t;
    t.push(Notice::Style::System, "goes by itself", 5);
    t.at(100);
    t.at(101);
    CHECK(t.tray.size() == 1);
    t.at(107);
    t.at(108);
    CHECK(t.tray.size() == 0);
    CHECK(t.tray.boxes().empty());

    Notice n;
    n.text = "from a script";
    n.script_id = 42;
    t.tray.push(n);
    t.at(109);
    t.tray.close_script(42);
    t.at(110);
    CHECK(t.tray.boxes().empty());

    // More than fit above the control panel: the oldest go first.
    int oldest = 0;
    for (int i = 0; i < 12; ++i) {
        const int id = t.push(Notice::Style::System, "news " + std::to_string(i));
        if (i == 0) oldest = id;
        t.at(111 + i * 0.01);
    }
    t.at(120);
    const auto boxes = t.tray.boxes();
    CHECK(t.tray.size() < 12);
    for (const auto& box : boxes) {
        CHECK(box.id != oldest);
        CHECK(box.y + box.h <= 720);
    }
}

TEST_CASE("Notification tray: a long message widens to kMaxWidth, then grows down")
{
    Tray t;
    t.push(Notice::Style::System, "short");
    std::string long_text;
    for (int i = 0; i < 40; ++i) long_text += "word ";
    t.push(Notice::Style::System, long_text);
    t.at(100);
    t.at(102);
    const auto b = t.tray.boxes();
    CHECK(b[1].w == 271 && b[1].h == 60);
    CHECK(b[0].w == 350);
    CHECK(b[0].h > 60);

    // Text wraps at spaces and newlines.
    const auto lines = t.tray.wrap("one two\nthree", 1000);
    CHECK(lines.size() == 2);
    CHECK(lines[0] == "one two");

    // The game's own texts end lines with a lone return (the fridge's food
    // check); a return and a newline are one line's end.
    const auto fridge = t.tray.wrap("Fridge\rCurrent Level:  284\rTotal Capacity:  300", 1000);
    CHECK(fridge.size() == 3);
    CHECK(fridge[1] == "Current Level:  284");
    CHECK(t.tray.wrap("one\r\ntwo", 1000).size() == 2);
}
