// The same five entries in forms that remove one obstacle at a time.
// Which versions of "look up 20" become "return 200"?
#include <map>
#include <memory>

struct Node {
  const Node *left, *right;
  int key, value;
};

static inline int walk(const Node *n, int k)
{
  while (n)
  {
    if (k == n->key)
    {
      return n->value;
    }
    n = k < n->key ? n->left : n->right;
  }
  return -1;
}

// A: constant data, tree walk. No dynamic initialisation, no heap.
static const Node n10{nullptr, nullptr, 10, 100}, n20{&n10, nullptr, 20, 200}, n40{nullptr, nullptr, 40, 400},
    n1000{&n40, nullptr, 1000, 7}, n30{&n20, &n1000, 30, 300};

int constant_tree() { return walk(&n30, 20); }

// B: same tree on the heap, built and used inside one function.
int local_heap_tree()
{
  auto a = std::make_unique<Node>(Node{nullptr, nullptr, 10, 100});
  auto b = std::make_unique<Node>(Node{a.get(), nullptr, 20, 200});
  auto c = std::make_unique<Node>(Node{b.get(), nullptr, 30, 300});
  return walk(c.get(), 20);
}

// C: same tree, but the root is set by a dynamic initialiser using the heap.
static const Node *const heap_root =
    new Node{new Node{new Node{nullptr, nullptr, 10, 100}, nullptr, 20, 200}, nullptr, 30, 300};

int dynamic_heap_tree() { return walk(heap_root, 20); }

// D: std::map built and used inside one function: no global, no guard.
int local_std_map()
{
  const std::map<int, int> m = {{10, 100}, {20, 200}, {30, 300}};
  return m.at(20);
}

// E: one-element local std::map.
int local_std_map_one()
{
  const std::map<int, int> m = {{20, 200}};
  return m.at(20);
}
