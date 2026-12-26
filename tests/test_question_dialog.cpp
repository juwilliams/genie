#include "test_framework.h"

#include "app/question_dialog.h"

#include <string>

namespace {
int count(const std::string& in, const std::string& what)
{
    int n = 0;
    for (size_t at = in.find(what); at != std::string::npos; at = in.find(what, at + 1)) ++n;
    return n;
}
} // namespace

TEST_CASE("Question dialog: a button for each answer, in a row, and room for the message")
{
    const genie::Question job{"Online Job Finder", "Want it?", {"Take Job", "Look Again", "End Search"}};
    const std::string layout = genie::question_layout(job, 100);
    CHECK(count(layout, "GZWinBtn iid") == 3);
    CHECK(count(layout, "id=0x000a0001") == 1);
    CHECK(count(layout, "id=0x000a0003") == 1);
    CHECK(count(layout, "GZWinText iid") == 2);
    // A longer message makes a taller window.
    CHECK(layout != genie::question_layout(job, 200));
    // Texts aren't written into the layout: they may hold quotes.
    CHECK(count(layout, "Take Job") == 0);

    const genie::Question told{"", "Congratulations!", {"OK"}};
    CHECK(count(genie::question_layout(told, 20), "GZWinBtn iid") == 1);
}
