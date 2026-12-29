#include <llvm/Support/Process.h>
#include <llvm/Support/raw_ostream.h>
#include <two-phase-opt/plugin/common/PluginUtil.h>

namespace airec {

std::optional<std::string> PluginUtil::getEnvironment(llvm::StringRef name) { return llvm::sys::Process::GetEnv(name); }

void PluginUtil::report(llvm::StringRef phase, const llvm::Twine &message)
{
  static const bool isEnabled = getEnvironment("AIREC_REPORT").has_value();
  if (isEnabled)
  {
    llvm::errs() << phase << ": " << message << "\n";
  }
}

} // namespace airec
