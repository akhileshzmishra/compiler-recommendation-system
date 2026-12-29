// Checks for errors: throws a std::runtime_error that says where the check is.
#pragma once
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace airec {

// If HasFailed, throws std::runtime_error("File.cpp:12: function: message").
// Message is a string, or a function that returns one. Use a function when the
// message is costly to build, or only valid after a failure.
// Leave out the last three arguments: the compiler fills in the caller's.
// (std::source_location needs C++20, and the plugin is built as C++17.)
template <class MessageOrBuilder>
void throwRunTimeErrorIf(bool HasFailed, MessageOrBuilder &&Message, const char *File = __builtin_FILE(),
                         int Line = __builtin_LINE(), const char *Function = __builtin_FUNCTION())
{
  if (!HasFailed)
  {
    return;
  }
  std::string_view FileName = File;
  FileName.remove_prefix(FileName.rfind('/') + 1); // npos + 1 is 0
  std::string Text = std::string(FileName) + ":" + std::to_string(Line) + ": " + Function + ": ";
  if constexpr (std::is_invocable_v<MessageOrBuilder>)
  {
    Text += std::forward<MessageOrBuilder>(Message)();
  }
  else
  {
    Text += std::forward<MessageOrBuilder>(Message);
  }
  throw std::runtime_error(Text);
}

} // namespace airec
