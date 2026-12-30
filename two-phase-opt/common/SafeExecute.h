// Turns exceptions into ordinary results, so that callers need no try and catch.
#pragma once
#include <cstdio>
#include <exception>
#include <type_traits>
#include <utility>

namespace airec {

// Returns run(). If it throws a std::exception, returns onError(exception)
// instead. Anything else that is thrown is passed on.
template <class Operation, class ErrorHandler>
std::invoke_result_t<Operation> safeExecute(Operation &&run, ErrorHandler &&onError)
{
  try
  {
    return std::forward<Operation>(run)();
  }
  catch (const std::exception &error)
  {
    return std::forward<ErrorHandler>(onError)(error);
  }
}

// For main(): prints the error after the program's name and returns 1.
template <class Operation> int safeMain(const char *programName, Operation &&run)
{
  return safeExecute(std::forward<Operation>(run), [&](const std::exception &error) {
    fprintf(stderr, "%s: %s\n", programName, error.what());
    return 1;
  });
}

} // namespace airec
