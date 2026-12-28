#include "report.h"

#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <cctype>
#include <format>
#include <iterator>
#include <ranges>

namespace mocheck {
namespace {

/// The last write to the variable `read` refers to, made by another thread.
const Event *other_writer(const Event &read, const Failure &failure)
{
    const Event *found = nullptr;
    for (const Thread &t : failure.threads)
        for (const Event &e : t.events)
            if (t.id != read.id.thread && e.access && !e.access->is_read &&
                !e.access->variable.empty() && e.access->variable == read.access->variable)
                found = &e;
    return found;
}

std::string describe(const Event &event, const Failure &failure)
{
    if (event.failed_assert)
        return "assertion fails here";
    if (!event.access) // a fence, printed as "Facq" and so on
        return std::format("{} fence",
                           mode_name(event.label.substr(1, event.label.find(' ') - 1)));

    const Access &a = *event.access;
    const std::string variable = a.variable.empty() ? "(unnamed memory)" : a.variable;
    if (a.from == Access::From::uninitialised)
        return std::format("reads {} before its initialisation is visible  [{}]", variable,
                           a.order);
    std::string text = std::format("{} {} = {}  [{}{}]", a.is_read ? "reads" : "writes", variable,
                                   a.value, a.order, a.is_rmw ? " rmw" : "");
    if (a.from == Access::From::initial_value) {
        text += "  from the initial value";
        if (const Event *w = other_writer(event, failure))
            text += std::format(" (thread {} also writes it, line {})", w->id.thread,
                                w->line.value_or(0));
    } else if (a.from == Access::From::event) {
        if (const Event *w = failure.find(a.source))
            text += std::format("  from thread {}, line {}", a.source.thread, w->line.value_or(0));
    }
    return text;
}

void append_failure(std::string &text, const Failure &failure)
{
    const auto out = std::back_inserter(text);
    std::string error = failure.error;
    std::ranges::transform(error, error.begin(), [](unsigned char c) { return std::tolower(c); });
    std::format_to(out, "\nWhat goes wrong: {}", error);
    if (!failure.assertion.empty())
        std::format_to(out, ": assert({})", failure.assertion);
    text += '\n';

    if (error.contains("race") && failure.culprits.size() == 2) {
        const Event *a = failure.find(failure.culprits[0]);
        const Event *b = failure.find(failure.culprits[1]);
        if (a && b)
            std::format_to(out,
                           "  Lines {} and {} access the same memory and nothing orders them.\n",
                           a->line.value_or(0), b->line.value_or(0));
    }

    text += "\nExample execution (each thread in program order):\n";
    for (const Thread &t : failure.threads) {
        if (std::ranges::none_of(t.events, &Event::shown))
            continue;
        text += t.id == 0 ? "  main thread" : std::format("  thread {}", t.id);
        if (t.started_line)
            std::format_to(out, ", started at line {}", *t.started_line);
        text += '\n';
        for (const Event &e : t.events | std::views::filter(&Event::shown))
            std::format_to(out, "   {} line {:<4} {}\n",
                           std::ranges::contains(failure.culprits, e.id) ? ">>" : "  ",
                           e.line.value_or(0), describe(e, failure));
    }
}

void append_fixes(std::string &text, const std::vector<Fix> &fixes)
{
    const auto out = std::back_inserter(text);
    if (fixes.size() == 1)
        text += "\nToo weak:\n";
    else
        std::format_to(out, "\nToo weak (any one of these {} changes is enough):\n", fixes.size());
    for (const Fix &fix : fixes)
        for (const Strengthening &s : fix) {
            const bool bullet = fixes.size() == 1 || &s == &fix.front();
            std::format_to(out, "  {} line {}: {} uses {}, needs {}\n      {}\n",
                           bullet ? '-' : ' ', s.site.line,
                           s.site.op.empty() ? "this constant" : s.site.op + "()",
                           name(s.site.order), name(s.needed), s.site.text);
        }
}

void write_failure(llvm::json::OStream &json, const Failure &failure)
{
    json.attribute("error", failure.error);
    json.attribute("assertion", llvm::json::fixUTF8(failure.assertion));
    json.attributeArray("threads", [&] {
        for (const Thread &t : failure.threads)
            json.object([&] {
                json.attribute("id", t.id);
                json.attribute("started_line", t.started_line);
                json.attributeArray("events", [&] {
                    for (const Event &e : t.events | std::views::filter(&Event::shown))
                        json.object([&] {
                            json.attribute("line", e.line);
                            json.attribute("event", llvm::json::fixUTF8(e.label));
                        });
                });
            });
    });
}

void write_report(llvm::json::OStream &json, const Report &report)
{
    json.attribute("file", llvm::json::fixUTF8(report.file));
    json.attribute("verdict", llvm::StringRef(name(report.verdict)));
    json.attribute("reason", llvm::json::fixUTF8(report.reason));
    if (report.failure)
        json.attributeObject("failure", [&] { write_failure(json, *report.failure); });
    else
        json.attribute("failure", nullptr);
    json.attributeArray("notes", [&] {
        for (const auto &note : report.notes)
            json.value(note);
    });
    json.attributeArray("fixes", [&] {
        for (const Fix &fix : report.fixes)
            json.array([&] {
                for (const auto &[site, needed] : fix)
                    json.object([&] {
                        json.attribute("line", site.line);
                        json.attribute("op", llvm::json::fixUTF8(site.op));
                        json.attribute("order", llvm::StringRef(name(site.order)));
                        json.attribute("needs", llvm::StringRef(name(needed)));
                    });
            });
    });
}

} // namespace

std::string to_text(const Report &report)
{
    std::string text =
        std::format("{}: {}\n  {}\n", report.file, name(report.verdict), report.reason);
    if (report.failure)
        append_failure(text, *report.failure);
    if (!report.fixes.empty())
        append_fixes(text, report.fixes);
    for (const auto &note : report.notes)
        text += "\nNote: " + note + '\n';
    return text;
}

std::string to_json(std::span<const Report> reports)
{
    std::string text;
    llvm::raw_string_ostream stream(text);
    llvm::json::OStream json(stream, 2);
    json.array([&] {
        for (const Report &report : reports)
            json.object([&] { write_report(json, report); });
    });
    stream << '\n';
    return text;
}

} // namespace mocheck
