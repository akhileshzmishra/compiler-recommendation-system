// Sends one prompt to the Claude API and returns the answer. There is no official
// C++ SDK, so this uses the HTTP API through the `curl` program.
#pragma once
#include <random>
#include <two-phase-opt/common/ThrowRunTimeErrorIf.h>
#include <two-phase-opt/tools/common.h>

struct ClaudeAnswer {
  std::string Text, Model, StopReason;
  json Usage;
};

// The header line that signs a request in. An API key wins, as in the official tools; otherwise
// the sign-in made by `ant auth login` is used. The secret is never printed or stored.
inline std::string claudeCredentials()
{
  auto Clean = [](std::string S) {
    while (!S.empty() && isspace(static_cast<unsigned char>(S.back())))
    {
      S.pop_back();
    }
    airec::throwRunTimeErrorIf(S.empty() || S.find_first_of("\"\\\r\n") != std::string::npos,
                               "the API credential is empty or malformed");
    return S;
  };
  if (std::string Key = getenvOr("ANTHROPIC_API_KEY", ""); !Key.empty())
  {
    return "x-api-key: " + Clean(Key);
  }
  Result R = run({"ant", "auth", "print-credentials", "--access-token"});
  airec::throwRunTimeErrorIf(R.Code != 0, "not signed in. Run `ant auth login`, or set ANTHROPIC_API_KEY.");
  return "Authorization: Bearer " + Clean(R.Out);
}

struct ClaudeOptions {
  std::string Model = "claude-opus-5-6";
  std::string Effort = "high"; // low, medium, high, xhigh or max
  int MaxTokens = 64000;
  std::string Url = "https://api.anthropic.com";
};

// Puts the answer together from the server-sent events of a streamed reply.
inline ClaudeAnswer readClaudeStream(const std::string &Stream)
{
  ClaudeAnswer A;
  bool Finished = false;
  std::istringstream In(Stream);
  for (std::string Line; std::getline(In, Line);)
  {
    if (!Line.starts_with("data:"))
    {
      continue;
    }
    json E = json::parse(Line.substr(5));
    std::string Type = E.value("type", "");
    if (Type == "message_start")
    {
      A.Model = E["message"].value("model", "");
      A.Usage = E["message"].value("usage", json::object());
    }
    else if (Type == "content_block_start")
    {
      const json &B = E["content_block"];
      if (B.value("type", "") == "text")
      {
        A.Text += B.value("text", "");
      }
      if (B.value("type", "") == "fallback")
      {
        A.Model = B.at("to").value("model", A.Model); // another model took over
      }
    }
    else if (Type == "content_block_delta")
    {
      if (E["delta"].value("type", "") == "text_delta")
      {
        A.Text += E["delta"].value("text", "");
      }
    }
    else if (Type == "message_delta")
    {
      if (E["delta"].contains("stop_reason") && E["delta"]["stop_reason"].is_string())
      {
        A.StopReason = E["delta"]["stop_reason"];
      }
      if (E.contains("usage"))
      {
        A.Usage.update(E["usage"]);
      }
    }
    else if (Type == "message_stop")
    {
      Finished = true;
    }
    airec::throwRunTimeErrorIf(Type == "error",
                               [&] { return "the API stopped in the middle of an answer: " + E["error"].dump(); });
  }
  airec::throwRunTimeErrorIf(!Finished, "the connection closed before the answer was complete");
  return A;
}

inline ClaudeAnswer askClaude(const std::string &Prompt, const ClaudeOptions &O = {})
{
  TempDir T;
  json Body{{"model", O.Model},
            {"max_tokens", O.MaxTokens},
            {"stream", true},
            {"thinking", {{"type", "adaptive"}}},
            {"output_config", {{"effort", O.Effort}}},
            {"fallbacks", "default"}, // if a safety filter declines, the API retries on another model
            {"messages", json::array({{{"role", "user"}, {"content", Prompt}}})}};
  writeFile(T / "body.json", Body.dump());
  for (int Try = 0;; Try++)
  {
    // The credential goes through stdin, because command lines are visible to other users.
    std::string Config = "header = \"" + claudeCredentials() + "\"\n";
    Result R = run({"curl",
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
                    "@" + (T / "body.json").string(),
                    "--output",
                    (T / "reply").string(),
                    "--write-out",
                    "%{http_code}",
                    O.Url + "/v1/messages"},
                   {.Input = Config});
    airec::throwRunTimeErrorIf(R.Code == 127, "the `curl` program is needed and was not found");
    int Status = atoi(R.Out.c_str());
    if (R.Code == 0 && Status == 200)
    {
      ClaudeAnswer A = readClaudeStream(readFile(T / "reply"));
      airec::throwRunTimeErrorIf(A.StopReason != "end_turn", [&] {
        return "the model did not finish its answer (stop reason: " + A.StopReason + ")";
      });
      return A;
    }
    bool Temporary = Status == 0 || Status == 408 || Status == 409 || Status == 429 || Status >= 500;
    airec::throwRunTimeErrorIf(!Temporary || Try == 4, [&] {
      std::string Detail = Status && fs::exists(T / "reply") ? readFile(T / "reply") : R.Err;
      return std::format("the API call failed (HTTP {}): {}", Status, Detail);
    });
    static thread_local std::mt19937 G(std::random_device{}());
    std::this_thread::sleep_for(std::chrono::milliseconds((2000 << Try) + G() % 1000));
  }
}
