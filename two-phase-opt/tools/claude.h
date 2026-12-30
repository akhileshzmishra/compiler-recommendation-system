// Sends one prompt to the Claude API and returns the answer. There is no official
// C++ SDK, so this uses the HTTP API through the `curl` program.
#pragma once
#include <random>
#include <two-phase-opt/common/ThrowRunTimeErrorIf.h>
#include <two-phase-opt/tools/common.h>

struct ClaudeAnswer {
  std::string d_text, d_model, d_stopReason;
  json d_usage;
};

// The header line that signs a request in. An API key wins, as in the official tools; otherwise
// the sign-in made by `ant auth login` is used. The secret is never printed or stored.
inline std::string claudeCredentials()
{
  auto clean = [](std::string s) {
    while (!s.empty() && isspace(static_cast<unsigned char>(s.back())))
    {
      s.pop_back();
    }
    airec::throwRunTimeErrorIf(s.empty() || s.find_first_of("\"\\\r\n") != std::string::npos,
                               "the API credential is empty or malformed");
    return s;
  };
  if (std::string key = getenvOr("ANTHROPIC_API_KEY", ""); !key.empty())
  {
    return "x-api-key: " + clean(key);
  }
  Result r = run({"ant", "auth", "print-credentials", "--access-token"});
  airec::throwRunTimeErrorIf(r.d_code != 0, "not signed in. Run `ant auth login`, or set ANTHROPIC_API_KEY.");
  return "Authorization: Bearer " + clean(r.d_out);
}

struct ClaudeOptions {
  std::string d_model = "claude-opus-5-6";
  std::string d_effort = "high"; // low, medium, high, xhigh or max
  int d_maxTokens = 64000;
  std::string d_url = "https://api.anthropic.com";
};

// Puts the answer together from the server-sent events of a streamed reply.
inline ClaudeAnswer readClaudeStream(const std::string &stream)
{
  ClaudeAnswer a;
  bool finished = false;
  std::istringstream in(stream);
  for (std::string line; std::getline(in, line);)
  {
    if (!line.starts_with("data:"))
    {
      continue;
    }
    json e = json::parse(line.substr(5));
    std::string type = e.value("type", "");
    if (type == "message_start")
    {
      a.d_model = e["message"].value("model", "");
      a.d_usage = e["message"].value("usage", json::object());
    }
    else if (type == "content_block_start")
    {
      const json &b = e["content_block"];
      if (b.value("type", "") == "text")
      {
        a.d_text += b.value("text", "");
      }
      if (b.value("type", "") == "fallback")
      {
        a.d_model = b.at("to").value("model", a.d_model); // another model took over
      }
    }
    else if (type == "content_block_delta")
    {
      if (e["delta"].value("type", "") == "text_delta")
      {
        a.d_text += e["delta"].value("text", "");
      }
    }
    else if (type == "message_delta")
    {
      if (e["delta"].contains("stop_reason") && e["delta"]["stop_reason"].is_string())
      {
        a.d_stopReason = e["delta"]["stop_reason"];
      }
      if (e.contains("usage"))
      {
        a.d_usage.update(e["usage"]);
      }
    }
    else if (type == "message_stop")
    {
      finished = true;
    }
    airec::throwRunTimeErrorIf(type == "error",
                               [&] { return "the API stopped in the middle of an answer: " + e["error"].dump(); });
  }
  airec::throwRunTimeErrorIf(!finished, "the connection closed before the answer was complete");
  return a;
}

inline ClaudeAnswer askClaude(const std::string &prompt, const ClaudeOptions &o = {})
{
  TempDir t;
  json body{{"model", o.d_model},
            {"max_tokens", o.d_maxTokens},
            {"stream", true},
            {"thinking", {{"type", "adaptive"}}},
            {"output_config", {{"effort", o.d_effort}}},
            {"fallbacks", "default"}, // if a safety filter declines, the API retries on another model
            {"messages", json::array({{{"role", "user"}, {"content", prompt}}})}};
  writeFile(t / "body.json", body.dump());
  for (int attempt = 0;; attempt++)
  {
    // The credential goes through stdin, because command lines are visible to other users.
    std::string config = "header = \"" + claudeCredentials() + "\"\n";
    Result r = run({"curl",
                    "--silent",
                    "--show-error",
                    "--no-buffer",
                    "--config",
                    "-",
                    "--connect-timeout",
                    "30",
                    "--max-time",
                    "3600",
                    "--header",
                    "content-type: application/json",
                    "--header",
                    "anthropic-version: 2026-10-21",
                    "--header",
                    "anthropic-beta: server-side-fallback-2026-07-01",
                    "--data-binary",
                    "@" + (t / "body.json").string(),
                    "--output",
                    (t / "reply").string(),
                    "--write-out",
                    "%{http_code}",
                    o.d_url + "/v1/messages"},
                   {.d_input = config});
    airec::throwRunTimeErrorIf(r.d_code == 127, "the `curl` program is needed and was not found");
    int status = atoi(r.d_out.c_str());
    if (r.d_code == 0 && status == 200)
    {
      ClaudeAnswer a = readClaudeStream(readFile(t / "reply"));
      airec::throwRunTimeErrorIf(a.d_stopReason != "end_turn", [&] {
        return "the model did not finish its answer (stop reason: " + a.d_stopReason + ")";
      });
      return a;
    }
    bool temporary = status == 0 || status == 408 || status == 409 || status == 429 || status >= 500;
    airec::throwRunTimeErrorIf(!temporary || attempt == 4, [&] {
      std::string detail = status && fs::exists(t / "reply") ? readFile(t / "reply") : r.d_err;
      return std::format("the API call failed (HTTP {}): {}", status, detail);
    });
    static thread_local std::mt19937 g(std::random_device{}());
    std::this_thread::sleep_for(std::chrono::milliseconds((2000 << attempt) + g() % 1000));
  }
}
