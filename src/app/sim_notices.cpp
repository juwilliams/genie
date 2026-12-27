// The lot's text notifications: what the objects' scripts tell the player
// with the Dialog primitive's "TNS" types ("Some visitors have arrived to
// welcome you to the neighborhood", a Sim's "Okay, I'll be right over"),
// their tokens filled in, handed to the HUD's notification tray.

#include "app/menu_screens.h"
#include "app/neighborhood_view.h"

#include "content/buy_catalog.h"
#include "content/neighborhood_households.h"
#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace genie {

namespace {

constexpr uint32_t kCatalogStringsType = 0x43545353; // CTSS
constexpr uint8_t kLanguage = 1;                      // US English, as the rest of the lot's text

bool starts_with_nocase(std::string_view s, std::string_view prefix)
{
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) return false;
    }
    return true;
}

} // namespace

bool NeighborhoodView::hook_notices()
{
    m_vm.notify = [this](const SimAntics::Notification& n) { return script_notice(n); };
    return true;
}

std::vector<NeighborhoodView::NoticeEvent> NeighborhoodView::take_notices()
{
    std::vector<NoticeEvent> out;
    out.swap(m_notices);
    return out;
}

int NeighborhoodView::post_notice(Notice notice)
{
    notice.script_id = m_next_notice++;
    const int id = notice.script_id;
    m_notices.push_back({NoticeEvent::Kind::Show, std::move(notice)});
    return id;
}

std::string NeighborhoodView::notice_name(int16_t object, bool full)
{
    auto o = m_vm_objects.find(object);
    if (o == m_vm_objects.end()) return {};
    const VmObject& v = o->second;
    if (v.person) {
        if (auto f = m_hood_characters.find(v.guid); f != m_hood_characters.end()) {
            if (auto card = load_sim_card(f->second, kLanguage)) {
                return full && !card->last_name.empty() ? card->first_name + " " + card->last_name : card->first_name;
            }
        }
        return {};
    }
    // An object: its catalog name, else the name its definition was given.
    if (const ObjectDefinition* def = m_definitions.find(v.guid)) {
        std::string error;
        const uint16_t table = def->fields[objd_field::CatalogStrings];
        if (auto data = m_resources.read({kCatalogStringsType, def->group, table, 0}, error)) {
            if (auto t = StringTable::parse(*data, error)) {
                if (auto name = t->get(0, kLanguage); name && !name->empty()) return *name;
            }
        }
        return def->name;
    }
    return {};
}

static std::string clock_hour(int hour)
{
    const int h = ((hour % 24) + 24) % 24;
    return std::format("{} {}", h % 12 ? h % 12 : 12, h < 12 ? "AM" : "PM");
}

static std::string work_days(uint16_t flags)
{
    static constexpr const char* kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    std::string out;
    for (size_t i = 0; i < std::size(kDays); ++i) {
        if (flags >> i & 1) out += (out.empty() ? "" : ", ") + std::string(kDays[i]);
    }
    return out;
}

std::string NeighborhoodView::offered_name(const SimAntics::ActionString& a, int16_t me)
{
    if (a.name.find('$') == std::string::npos) return a.name;
    SimAntics::Notification n;
    n.text = a.name;
    n.me = me;
    n.stack_object = a.args[0];
    n.locals = a.locals;
    n.private_group = a.private_group;
    std::copy(a.args.begin() + 1, a.args.end(), n.temps.begin());
    return fill_notice_tokens(n);
}

std::string NeighborhoodView::fill_notice_tokens(const SimAntics::Notification& n)
{
    // The game's tokens: $Me (the one running the script), $Object (its
    // stack object), $Local:N / $Temp:N / $Param:N (a number), $NameLocal:N
    // (the name of the object whose id is in local N), $NeighborLocal:N (a
    // Sim by neighbor id), $Neighbor (the stack object, a Sim), $FullName,
    // $PrivateString:N:M (text), $Money:N:M, and $$ for a dollar sign before a number. Case doesn't matter.
    auto value = [](const auto& values, int i) -> std::optional<int16_t> {
        if (i < 0 || static_cast<size_t>(i) >= values.size()) return std::nullopt;
        return values[static_cast<size_t>(i)];
    };
    auto neighbor_name = [&](int16_t neighbor) -> std::string {
        for (const auto& [guid, id] : m_neighbor_ids) {
            if (id != static_cast<uint16_t>(neighbor)) continue;
            if (auto f = m_hood_characters.find(guid); f != m_hood_characters.end()) {
                if (auto card = load_sim_card(f->second, kLanguage)) return card->first_name;
            }
        }
        return {};
    };
    const std::string& in = n.text;
    std::string out;
    size_t i = 0;
    while (i < in.size()) {
        if (in[i] != '$') {
            out += in[i++];
            continue;
        }
        if (i + 1 < in.size() && in[i + 1] == '$') {
            out += '$';
            ++i;
            continue;
        }
        // The token: letters, then any ":number" parts.
        size_t end = i + 1;
        while (end < in.size() && std::isalpha(static_cast<unsigned char>(in[end]))) ++end;
        const size_t letters = end;
        std::vector<int> numbers;
        while (end + 1 < in.size() && in[end] == ':' && std::isdigit(static_cast<unsigned char>(in[end + 1]))) {
            int v = 0;
            ++end;
            while (end < in.size() && std::isdigit(static_cast<unsigned char>(in[end]))) v = v * 10 + (in[end++] - '0');
            numbers.push_back(v);
        }
        const std::string_view word(in.data() + i + 1, letters - i - 1);
        const int arg = numbers.empty() ? 0 : numbers[0];
        std::optional<std::string> text;
        auto is = [&](std::string_view name) { return word.size() == name.size() && starts_with_nocase(word, name); };
        if (is("Me")) text = notice_name(n.me);
        else if (is("FullName")) text = notice_name(n.me, true);
        else if (is("Family")) {
            // A visitor's last name ("Greet The Goth Family").
            const std::string first = notice_name(n.stack_object), whole = notice_name(n.stack_object, true);
            if (whole.size() > first.size() + 1) text = whole.substr(first.size() + 1);
        }
        else if (is("Object") || is("Neighbor")) text = notice_name(n.stack_object);
        else if (is("Local")) { if (auto v = value(n.locals, arg)) text = std::to_string(*v); }
        else if (is("Temp")) { if (auto v = value(n.temps, arg)) text = std::to_string(*v); }
        else if (is("Param")) { if (auto v = value(n.args, arg)) text = std::to_string(*v); }
        else if (is("NameLocal")) { if (auto v = value(n.locals, arg)) text = notice_name(*v); }
        else if (is("FullNameLocal")) { if (auto v = value(n.locals, arg)) text = notice_name(*v, true); }
        else if (is("NeighborLocal")) { if (auto v = value(n.locals, arg)) text = neighbor_name(*v); }
        else if (is("TimeLocal")) { if (auto v = value(n.locals, arg)) text = clock_hour(*v); }
        else if (is("DayFlags")) { if (auto v = value(n.locals, arg)) text = work_days(static_cast<uint16_t>(*v)); }
        else if (is("JobTitle")) {
            // An entry of a career's titles (its table 0x93): which one is in
            // a local, and the career's object in another.
            const auto entry = value(n.locals, arg), job = value(n.locals, numbers.size() > 1 ? numbers[1] : 0);
            const auto career = job ? m_vm_objects.find(*job) : m_vm_objects.end();
            if (entry && career != m_vm_objects.end()) text = text_entry(career->second.private_group, 0x93, static_cast<uint16_t>(*entry));
        }
        else if (is("PrivateString") || is("AspirationString")) {
            // An entry of a list of text: which list is in one local, and
            // which entry, from 1, in another ("Party Score: Good Time"). An
            // aspiration's levels ("Fat Cat") are in the live mode's text.
            const auto table = value(n.locals, arg), entry = value(n.locals, numbers.size() > 1 ? numbers[1] : -1);
            if (table && entry && *entry > 0) {
                const auto number = static_cast<uint16_t>(*entry - 1);
                text = is("PrivateString") ? text_entry(n.private_group, static_cast<uint16_t>(*table), number)
                                           : GameText(m_resources, kLanguage).get("Live.package", static_cast<uint16_t>(*table), number);
            }
        }
        else if (is("Money") || is("Cash")) {
            // An amount too large for one local: its low half and its high.
            const auto low = value(n.locals, arg), high = value(n.locals, numbers.size() > 1 ? numbers[1] : -1);
            if (low && high) text = std::to_string(static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint16_t>(*high)) << 16 | static_cast<uint16_t>(*low)));
        }
        else if (is("CatalogLocal")) {
            if (auto v = value(n.locals, arg)) {
                if (const ObjectDefinition* def = m_definitions.find(static_cast<uint32_t>(static_cast<uint16_t>(*v)))) text = def->name;
            }
        }
        if (text) {
            out += *text;
        } else {
            // Not known yet: left as the script wrote it, so the gap shows.
            log::debug("Notification token not filled in: {}", in.substr(i, end - i));
            out.append(in, i, end - i);
        }
        i = end;
    }
    // Lines end with a return and a line feed, or with a return alone (the
    // job offer's: hours, days and pay each on its own).
    std::string lines;
    for (size_t k = 0; k < out.size(); ++k) {
        if (out[k] != '\r') lines += out[k];
        else if (k + 1 == out.size() || out[k + 1] != '\n') lines += '\n';
    }
    return lines;
}

std::optional<Question> NeighborhoodView::question()
{
    if (m_selected < 0) return std::nullopt;
    for (const Walker& w : m_walkers) {
        if (!w.activity || !w.activity->thread || w.activity->thread->done) continue;
        const SimAntics::Wait& wait = w.activity->thread->wait;
        if (wait.kind != SimAntics::WaitKind::Question || !wait.question) continue;
        SimAntics::Notification n = *wait.question;
        const auto filled = [&](const std::string& text) {
            n.text = text;
            return fill_notice_tokens(n);
        };
        Question q;
        q.message = filled(wait.question->text);
        q.title = filled(wait.title);
        for (const std::string& b : wait.buttons) q.buttons.push_back(filled(b));
        return q;
    }
    return std::nullopt;
}

void NeighborhoodView::answer_question(int button)
{
    for (Walker& w : m_walkers) {
        if (!w.activity || !w.activity->thread || w.activity->thread->done) continue;
        SimAntics::Thread& t = *w.activity->thread;
        if (t.wait.kind != SimAntics::WaitKind::Question) continue;
        const auto asked = question();
        if (asked && button >= 0 && static_cast<size_t>(button) < asked->buttons.size()) {
            log::info("{} asked \"{}\": {}", w.activity->name, asked->message, asked->buttons[static_cast<size_t>(button)]);
        }
        m_vm.answer_question(t, button);
        follow_script(w);
        return;
    }
}

int NeighborhoodView::script_notice(const SimAntics::Notification& n)
{
    using Kind = SimAntics::Notification::Kind;
    if (n.kind == Kind::Stop) {
        if (n.id) m_notices.push_back({NoticeEvent::Kind::Stop, Notice{.script_id = n.id}});
        return n.id;
    }
    Notice notice;
    notice.text = fill_notice_tokens(n);
    if (notice.text.empty()) return 0;
    // Styles: 0 a Sim speaking, 1 the game, 2 the game with buttons, 3 a
    // birthday, 4 a Sim speaking about an object.
    notice.style = n.style == 0 || n.style == 4 ? Notice::Style::Sim
        : n.style == 2                          ? Notice::Style::SystemDialog
                                                : Notice::Style::System;
    // The face shown: the Sim speaking, or for the game's own the Sim it's about.
    auto character = [&](int16_t id) -> std::filesystem::path {
        auto o = m_vm_objects.find(id);
        if (o == m_vm_objects.end() || !o->second.person) return {};
        auto f = m_hood_characters.find(o->second.guid);
        return f == m_hood_characters.end() ? std::filesystem::path{} : f->second;
    };
    notice.character = character(n.me);
    if (notice.character.empty()) notice.character = character(n.stack_object);
    log::info("Notification ({}): {}", n.style, notice.text);
    if (n.kind == Kind::Show) {
        notice.script_id = m_next_notice++;
        const int id = notice.script_id;
        m_notices.push_back({NoticeEvent::Kind::Show, std::move(notice)});
        return id;
    }
    // Modify: new text for one already up; Append: more text after it.
    notice.script_id = n.id;
    m_notices.push_back({n.kind == Kind::Append ? NoticeEvent::Kind::Append : NoticeEvent::Kind::Modify, std::move(notice)});
    return n.id;
}

} // namespace genie
