#include <llvm/Support/Process.h>
#include <llvm/Support/raw_ostream.h>
#include <two-phase-opt/plugin/common/PluginUtil.h>

namespace airec {

std::optional<std::string> PluginUtil::getEnvironment(llvm::StringRef Name) { return llvm::sys::Process::GetEnv(Name); }

void PluginUtil::report(llvm::StringRef Phase, const llvm::Twine &Message)
{
  static const bool IsEnabled = getEnvironment("AIREC_REPORT").has_value();
  if (IsEnabled)
  {
    llvm::errs() << Phase << ": " << Message << "\n";
  }
}

} // namespace airec
