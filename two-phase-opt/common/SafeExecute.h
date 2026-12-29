// Turns exceptions into ordinary results, so that callers need no try and catch.
#pragma once
#include <cstdio>
#include <exception>
#include <type_traits>
#include <utility>

namespace airec {

// Returns Run(). If it throws a std::exception, returns OnError(exception)
// instead. Anything else that is thrown is passed on.
template <class Operation, class ErrorHandler>
std::invoke_result_t<Operation> safeExecute(Operation &&Run, ErrorHandler &&OnError)
{
  try
  {
    return std::forward<Operation>(Run)();
  }
  catch (const std::exception &Error)
  {
    return std::forward<ErrorHandler>(OnError)(Error);
  }
}

// For main(): prints the error after the program's name and returns 1.
template <class Operation> int safeMain(const char *ProgramName, Operation &&Run)
{
  return safeExecute(std::forward<Operation>(Run), [&](const std::exception &Error) {
    fprintf(stderr, "%s: %s\n", ProgramName, Error.what());
    return 1;
  });
}

} // namespace airec
