// Checks for errors: throws a std::runtime_error that says where the check is.
#pragma once
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace airec {

// If hasFailed, throws std::runtime_error("File.cpp:12: function: message").
// message is a string, or a function that returns one. Use a function when the
// message is costly to build, or only valid after a failure.
// Leave out the last three arguments: the compiler fills in the caller's.
// (std::source_location needs C++20, and the plugin is built as C++17.)
template <class MessageOrBuilder>
void throwRunTimeErrorIf(bool hasFailed, MessageOrBuilder &&message, const char *file = __builtin_FILE(),
                         int line = __builtin_LINE(), const char *function = __builtin_FUNCTION())
{
  if (!hasFailed)
  {
    return;
  }
  std::string_view fileName = file;
  fileName.remove_prefix(fileName.rfind('/') + 1); // npos + 1 is 0
  std::string text = std::string(fileName) + ":" + std::to_string(line) + ": " + function + ": ";
  if constexpr (std::is_invocable_v<MessageOrBuilder>)
  {
    text += std::forward<MessageOrBuilder>(message)();
  }
  else
  {
    text += std::forward<MessageOrBuilder>(message);
  }
  throw std::runtime_error(text);
}

} // namespace airec
