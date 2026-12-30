// Facts proved by the AST half (Consumer) and used by the IR half (Rewriter).
// Both halves live in one shared object, so a plain global carries them across.
#pragma once
#include <const-map-fold/plugin/Component.h>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace cmf {

enum class Op { At, Find, Count, Contains };

struct MapInfo {
  std::string d_name; // mangled name of the variable
  bool d_isStaticLocal = false;
  unsigned d_nodeSize = 0;                     // sizeof(_Rb_tree_node<value_type>)
  unsigned d_keyOffset = 0, d_valueOffset = 0; // offsets inside the node
  unsigned d_keySize = 0, d_valueSize = 0;
  std::vector<std::pair<Component, Component>> d_elements; // sorted, unique keys
  std::map<std::string, Op> d_methods;                     // mangled member function -> operation
};

extern std::vector<MapInfo> folds;
extern bool report;

} // namespace cmf
