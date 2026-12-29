// Reads a prompt on stdin and prints Claude's answer, for use as AIREC_MODEL.
// The prompt, which contains source code, is sent to api.anthropic.com.
#include <iostream>
#include <iterator>
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/tools/claude.h>

static int answerPrompt() {
  ClaudeOptions O;
  O.Model = getenvOr("AIREC_CLAUDE_MODEL", O.Model);
  O.Effort = getenvOr("AIREC_CLAUDE_EFFORT", O.Effort);
  O.Url = getenvOr("AIREC_CLAUDE_URL", O.Url);
  ClaudeAnswer A = askClaude(std::string(std::istreambuf_iterator<char>(std::cin), {}), O);
  std::cout << A.Text;
  std::cerr << "answered by " << A.Model << ", usage " << A.Usage.dump() << "\n";
  return 0;
}

int main() {
  return airec::safeMain("ask_claude", [&] { return answerPrompt(); });
}
