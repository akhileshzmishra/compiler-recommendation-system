// Reads a prompt on stdin and prints Claude's answer, for use as AIREC_MODEL.
// The prompt, which contains source code, is sent to api.anthropic.com.
#include <iostream>
#include <iterator>
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/tools/claude.h>

static int answerPrompt()
{
  ClaudeOptions o;
  o.d_model = getenvOr("AIREC_CLAUDE_MODEL", o.d_model);
  o.d_effort = getenvOr("AIREC_CLAUDE_EFFORT", o.d_effort);
  o.d_url = getenvOr("AIREC_CLAUDE_URL", o.d_url);
  ClaudeAnswer a = askClaude(std::string(std::istreambuf_iterator<char>(std::cin), {}), o);
  std::cout << a.d_text;
  std::cerr << "answered by " << a.d_model << ", usage " << a.d_usage.dump() << "\n";
  return 0;
}

int main()
{
  return airec::safeMain("ask_claude", [&] { return answerPrompt(); });
}
