// What the recommendation and application phases share.
#pragma once
#include <llvm/ADT/StringRef.h>
#include <llvm/ADT/Twine.h>
#include <optional>
#include <string>

namespace airec {

class PluginUtil {
public:
  PluginUtil() = delete;

  // Marks the annotations that carry a recommendation from Clang's AST to LLVM IR.
  static constexpr llvm::StringLiteral AnnotationPrefix = "airec:";

  static std::optional<std::string> getEnvironment(llvm::StringRef Name);

  // Prints "Phase: Message" if AIREC_REPORT is set.
  static void report(llvm::StringRef Phase, const llvm::Twine &Message);
};

} // namespace airec
