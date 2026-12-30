// One constant key or value of a map.
#pragma once
#include <cstdint>
#include <string>

namespace cmf {

enum class Kind { Int, Float, Double, CStr, NullPtr, StdString };

struct Component {
  Kind d_kind = Kind::Int;
  unsigned d_bits = 0;   // Int only
  uint64_t d_number = 0; // Int: value truncated to d_bits. Float/Double: bit pattern.
  std::string d_text;    // CStr / StdString contents
};

} // namespace cmf
