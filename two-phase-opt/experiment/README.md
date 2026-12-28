# Can a hosted model find changes that simple rules miss?

Ten files from nine open-source libraries (Ubuntu 24.04 source packages). `oss prepare` picks them by a fixed rule:
every file that compiles alone is ranked by the number of functions in it, then the first of each library is taken, then the largest left.
Files with test, fuzz, example, bench or extern in their path are skipped.

**Simple rules, no model:** try `freeze` on everything, a `table` for every function of one byte, and `specialize`
on the most common constant argument seen at calls in the same file. Result on 28 December 2026: 8 accepted changes.
They passed the safety check and lowered LLVM's estimated cost. Real speed has not been measured.

**Targets for the model:** no wrong results, at least 5 accepted changes the rules missed, and at least 2 benchmarks 5% faster.

## Asking the model

This step runs on your own computer. It needs a C++23 compiler (GCC 13 or Clang 17 and later) and `curl`, not Clang 20 or the plugin.

    c++ -std=c++23 -O2 -pthread -Itools -Ithird_party experiment/ask_all.cpp -o ask_all
    ant auth login   # or set ANTHROPIC_API_KEY, ant CLI: https://platform.claude.com/docs/en/cli-sdks-libraries/cli/quickstart
    ./ask_all experiment/questions.json answers.json

It sends only `questions.json`, which holds source code from those libraries, to api.anthropic.com. The model is `claude-opus-5-6`,
which requires 30-day data retention. If a safety filter declines a question, the API tries another Claude model; the answers file records which one answered.
Answers are saved as they arrive, so a second run continues where the first stopped.

`AIREC_CLAUDE_MODEL`, `AIREC_CLAUDE_EFFORT` and `AIREC_CLAUDE_URL` change the model, the effort and the address.

## Checking the answers

    build/oss prepare SOURCES WORK      # SOURCES holds one directory per library; WORK/generated/snappy holds snappy's configured headers
    build/oss evaluate WORK answers.json
