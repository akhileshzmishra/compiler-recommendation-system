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
  Kind K = Kind::Int;
  unsigned Bits = 0; // Int only
  uint64_t Int = 0;  // Int: value truncated to Bits. Float/Double: bit pattern.
  std::string Str;   // CStr / StdString contents
};

enum class Op { At, Find, Count, Contains };

struct MapInfo {
  std::string Name;                   // mangled name of the variable
  bool StaticLocal = false;
  unsigned NodeSize = 0;              // sizeof(_Rb_tree_node<value_type>)
  unsigned KeyOff = 0, ValOff = 0;    // offsets inside the node
  unsigned KeySize = 0, ValSize = 0;
  std::vector<std::pair<Component, Component>> Elems; // sorted, unique keys
  std::map<std::string, Op> Methods;  // mangled member function -> operation
};

extern std::vector<MapInfo> Folds;
extern bool Report;

} // namespace cmf
