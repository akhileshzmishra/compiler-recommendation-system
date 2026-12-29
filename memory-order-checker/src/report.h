#pragma once

#include "memory-order-checker/src/analysis.h"

#include <span>
#include <string>

namespace mocheck {

std::string to_text(const Report &report);
std::string to_json(std::span<const Report> reports);

} // namespace mocheck
