// Facts proved by the AST half (Analysis.cpp) and used by the IR half (Rewrite.cpp).
// Both halves live in one shared object, so a plain global carries them across.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace cmf {

enum class Kind { Int, Float, Double, CStr, NullPtr, StdString };

struct Component {
  Kind d_k = Kind::Int;
  unsigned d_bits = 0; // Int only
  uint64_t d_int = 0;  // Int: value truncated to d_bits. Float/Double: bit pattern.
  std::string d_str;   // CStr / StdString contents
};

enum class Op { At, Find, Count, Contains };

struct MapInfo {
  std::string d_name; // mangled name of the variable
  bool d_staticLocal = false;
  unsigned d_nodeSize = 0;             // sizeof(_Rb_tree_node<value_type>)
  unsigned d_keyOff = 0, d_valOff = 0; // offsets inside the node
  unsigned d_keySize = 0, d_valSize = 0;
  std::vector<std::pair<Component, Component>> d_elems; // sorted, unique keys
  std::map<std::string, Op> d_methods;                  // mangled member function -> operation
};

extern std::vector<MapInfo> folds;
extern bool report;

} // namespace cmf
