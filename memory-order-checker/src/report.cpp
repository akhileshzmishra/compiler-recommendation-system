#include <memory-order-checker/src/report.h>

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
  for (const Thread &t : failure.d_threads)
  {
    for (const Event &e : t.d_events)
    {
      if (t.d_id != read.d_id.d_thread && e.d_access && !e.d_access->d_isRead && !e.d_access->d_variable.empty() &&
          e.d_access->d_variable == read.d_access->d_variable)
      {
        found = &e;
      }
    }
  }
  return found;
}

std::string describe(const Event &event, const Failure &failure)
{
  if (event.d_failedAssert)
  {
    return "assertion fails here";
  }
  if (!event.d_access) // a fence, printed as "Facq" and so on
  {
    return std::format("{} fence", mode_name(event.d_label.substr(1, event.d_label.find(' ') - 1)));
  }

  const Access &a = *event.d_access;
  const std::string variable = a.d_variable.empty() ? "(unnamed memory)" : a.d_variable;
  if (a.d_from == Access::From::uninitialised)
  {
    return std::format("reads {} before its initialisation is visible  [{}]", variable, a.d_order);
  }
  std::string text = std::format("{} {} = {}  [{}{}]", a.d_isRead ? "reads" : "writes", variable, a.d_value, a.d_order,
                                 a.d_isRmw ? " rmw" : "");
  if (a.d_from == Access::From::initial_value)
  {
    text += "  from the initial value";
    if (const Event *w = other_writer(event, failure))
    {
      text += std::format(" (thread {} also writes it, line {})", w->d_id.d_thread, w->d_line.value_or(0));
    }
  }
  else if (a.d_from == Access::From::event)
  {
    if (const Event *w = failure.find(a.d_source))
    {
      text += std::format("  from thread {}, line {}", a.d_source.d_thread, w->d_line.value_or(0));
    }
  }
  return text;
}

void append_failure(std::string &text, const Failure &failure)
{
  const auto out = std::back_inserter(text);
  std::string error = failure.d_error;
  std::ranges::transform(error, error.begin(), [](unsigned char c) { return std::tolower(c); });
  std::format_to(out, "\nWhat goes wrong: {}", error);
  if (!failure.d_assertion.empty())
  {
    std::format_to(out, ": assert({})", failure.d_assertion);
  }
  text += '\n';

  if (error.contains("race") && failure.d_culprits.size() == 2)
  {
    const Event *a = failure.find(failure.d_culprits[0]);
    const Event *b = failure.find(failure.d_culprits[1]);
    if (a && b)
    {
      std::format_to(out, "  Lines {} and {} access the same memory and nothing orders them.\n", a->d_line.value_or(0),
                     b->d_line.value_or(0));
    }
  }

  text += "\nExample execution (each thread in program order):\n";
  for (const Thread &t : failure.d_threads)
  {
    if (std::ranges::none_of(t.d_events, &Event::d_shown))
    {
      continue;
    }
    text += t.d_id == 0 ? "  main thread" : std::format("  thread {}", t.d_id);
    if (t.d_startedLine)
    {
      std::format_to(out, ", started at line {}", *t.d_startedLine);
    }
    text += '\n';
    for (const Event &e : t.d_events | std::views::filter(&Event::d_shown))
    {
      std::format_to(out, "   {} line {:<4} {}\n", std::ranges::contains(failure.d_culprits, e.d_id) ? ">>" : "  ",
                     e.d_line.value_or(0), describe(e, failure));
    }
  }
}

void append_fixes(std::string &text, const std::vector<Fix> &fixes)
{
  const auto out = std::back_inserter(text);
  if (fixes.size() == 1)
  {
    text += "\nToo weak:\n";
  }
  else
  {
    std::format_to(out, "\nToo weak (any one of these {} changes is enough):\n", fixes.size());
  }
  for (const Fix &fix : fixes)
  {
    for (const Strengthening &s : fix)
    {
      const bool bullet = fixes.size() == 1 || &s == &fix.front();
      std::format_to(out, "  {} line {}: {} uses {}, needs {}\n      {}\n", bullet ? '-' : ' ', s.d_site.d_line,
                     s.d_site.d_op.empty() ? "this constant" : s.d_site.d_op + "()", name(s.d_site.d_order),
                     name(s.d_needed), s.d_site.d_text);
    }
  }
}

void write_failure(llvm::json::OStream &json, const Failure &failure)
{
  json.attribute("error", failure.d_error);
  json.attribute("assertion", llvm::json::fixUTF8(failure.d_assertion));
  json.attributeArray("threads", [&] {
    for (const Thread &t : failure.d_threads)
    {
      json.object([&] {
        json.attribute("id", t.d_id);
        json.attribute("started_line", t.d_startedLine);
        json.attributeArray("events", [&] {
          for (const Event &e : t.d_events | std::views::filter(&Event::d_shown))
          {
            json.object([&] {
              json.attribute("line", e.d_line);
              json.attribute("event", llvm::json::fixUTF8(e.d_label));
            });
          }
        });
      });
    }
  });
}

void write_report(llvm::json::OStream &json, const Report &report)
{
  json.attribute("file", llvm::json::fixUTF8(report.d_file));
  json.attribute("verdict", llvm::StringRef(name(report.d_verdict)));
  json.attribute("reason", llvm::json::fixUTF8(report.d_reason));
  if (report.d_failure)
  {
    json.attributeObject("failure", [&] { write_failure(json, *report.d_failure); });
  }
  else
  {
    json.attribute("failure", nullptr);
  }
  json.attributeArray("notes", [&] {
    for (const auto &note : report.d_notes)
    {
      json.value(note);
    }
  });
  json.attributeArray("fixes", [&] {
    for (const Fix &fix : report.d_fixes)
    {
      json.array([&] {
        for (const auto &[site, needed] : fix)
        {
          json.object([&] {
            json.attribute("line", site.d_line);
            json.attribute("op", llvm::json::fixUTF8(site.d_op));
            json.attribute("order", llvm::StringRef(name(site.d_order)));
            json.attribute("needs", llvm::StringRef(name(needed)));
          });
        }
      });
    }
  });
}

} // namespace

std::string to_text(const Report &report)
{
  std::string text = std::format("{}: {}\n  {}\n", report.d_file, name(report.d_verdict), report.d_reason);
  if (report.d_failure)
  {
    append_failure(text, *report.d_failure);
  }
  if (!report.d_fixes.empty())
  {
    append_fixes(text, report.d_fixes);
  }
  for (const auto &note : report.d_notes)
  {
    text += "\nNote: " + note + '\n';
  }
  return text;
}

std::string to_json(std::span<const Report> reports)
{
  std::string text;
  llvm::raw_string_ostream stream(text);
  llvm::json::OStream json(stream, 2);
  json.array([&] {
    for (const Report &report : reports)
    {
      json.object([&] { write_report(json, report); });
    }
  });
  stream << '\n';
  return text;
}

} // namespace mocheck
