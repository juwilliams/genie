#include "test_framework.h"

#include "ui/ui_script.h"

using namespace genie;
using namespace genie::ui;

TEST_CASE("ui properties parse quoted, list and bare values")
{
    auto p = parse_properties(R"(clsid=GZWinBtn id=0x0000002a area=(10,20,110,60) caption="Hello there" image={1234abcd,00000005} winflag_visible=yes)");
    CHECK(p["clsid"] == "GZWinBtn");
    CHECK(p["id"] == "0x0000002a");
    CHECK(p["area"] == "(10,20,110,60)");
    CHECK(p["caption"] == "Hello there");
    CHECK(p["image"] == "{1234abcd,00000005}");
    CHECK(p["winflag_visible"] == "yes");
}

TEST_CASE("ui script builds an element tree")
{
    const char* text =
        "# comment\n"
        "<LEGACY clsid=GZWinGen id=0x1 area=(0,0,800,600)>\n"
        "<CHILDREN>\n"
        "<LEGACY clsid=GZWinBMP id=0x2 area=(10,10,60,40) image={a,b}>\n"
        "<CHILDREN>\n"
        "<LEGACY clsid=GZWinText id=0x3 area=(1,2,3,4) caption=\"multi\nline\">\n"
        "</CHILDREN>\n"
        "<LEGACY clsid=GZWinBtn id=0x4 area=(100,100,200,130) captionres=(0x8000600,0x00010003) winflag_visible=no>\n"
        "</CHILDREN>\n"
        "<LEGACY clsid=GZWinFlatRect id=0x5 area=(0,0,5,5) fillcolor=(255,128,0)>\n";
    std::string err;
    auto s = Script::parse(text, err);
    CHECK(s.has_value());
    if (!s) return;
    CHECK(s->element_count == 5);
    CHECK(s->roots.size() == 2);
    auto* root = s->find(0x1);
    CHECK(root && root->children.size() == 2);
    CHECK(root && root->area.w == 800 && root->area.h == 600);

    auto* bmp = s->find(0x2);
    CHECK(bmp && bmp->parent == root);
    CHECK(bmp && bmp->area.x == 10 && bmp->area.w == 50 && bmp->area.h == 30);
    auto img = bmp ? bmp->get_image("image") : std::nullopt;
    CHECK(img && img->type == type_ids::Image && img->group == 0xA && img->instance == 0xB);

    auto* text_el = s->find(0x3);
    CHECK(text_el && text_el->parent == bmp);
    CHECK(text_el && text_el->get("caption") == std::optional<std::string_view>("multi\nline"));

    auto* btn = s->find(0x4);
    CHECK(btn && !btn->get_bool("winflag_visible", true));
    auto ref = btn ? btn->get_string_ref("captionres") : std::nullopt;
    CHECK(ref && ref->table.type == type_ids::TextList && ref->table.group == 0x8000600 && ref->table.instance == 0x1 && ref->index == 2);

    auto* rect = s->find(0x5);
    auto c = rect ? rect->get_color("fillcolor") : std::nullopt;
    CHECK(c && c->r == 255 && c->g == 128 && c->b == 0 && c->a == 255);
}

TEST_CASE("ui image keys may name their type first")
{
    std::string err;
    auto s = Script::parse("<LEGACY clsid=GZWinScrollbar2 id=0x7 area=(0,0,10,10) thumbimage={856ddbac,499db772,e9f50510}>\n", err);
    CHECK(s.has_value());
    if (!s) return;
    auto* bar = s->find(0x7);
    auto img = bar ? bar->get_image("thumbimage") : std::nullopt;
    CHECK(img && img->type == 0x856DDBAC && img->group == 0x499DB772 && img->instance == 0xE9F50510);
}

TEST_CASE("ui script rejects unbalanced children")
{
    std::string err;
    CHECK(!Script::parse("<CHILDREN>\n", err));
    CHECK(!Script::parse("<LEGACY id=0x1>\n</CHILDREN>\n", err));
    CHECK(!Script::parse("<LEGACY id=0x1>\n<CHILDREN>\n<LEGACY id=0x2>\n", err));
    CHECK(!Script::parse("not a tag\n", err));
}

#include "ui/font.h"

TEST_CASE("font style lines parse name and size")
{
    std::string name;
    float size = 0;
    CHECK(FontStyles::parse_line(R"(Heading      = "Some Family Name", "14", "bold|aa=on", 0a1b2c3d4e)", name, size));
    CHECK(name == "Heading");
    CHECK(size == 14.0f);
    CHECK(!FontStyles::parse_line("[Section]", name, size));
    CHECK(!FontStyles::parse_line("; comment = \"x\", \"5\"", name, size));
    CHECK(!FontStyles::parse_line("NoQuotes = 12", name, size));
}

TEST_CASE("font styles keep their faces, size and weight")
{
    std::string name;
    FontStyle style;
    CHECK(FontStyles::parse_style(R"(BodyText = "ITC Benguiat Gothic", "11", "bold|aa=bg", 0x085f0560)", name, style));
    CHECK(name == "BodyText");
    CHECK(style.size == 11.0f);
    CHECK(style.bold);
    CHECK(!style.italic);
    CHECK(!style.faces.empty() && style.faces.front() == "ITC Benguiat Gothic");
    CHECK(FontStyles::parse_style(R"(Tip = "HelveticaNeueLT Std Medium", "10", "aa=bg", 0x1)", name, style));
    CHECK(!style.bold);
    CHECK(style.size == 10.0f);
}

TEST_CASE("utf8 decoding handles multibyte and invalid input")
{
    auto cps = decode_utf8("A\xC3\xA9\xE2\x82\xAC\xFF");
    CHECK(cps.size() == 4);
    CHECK(cps[0] == 'A' && cps[1] == 0xE9 && cps[2] == 0x20AC && cps[3] == 0xFFFD);
}
