// Start-up-initialised objects of many types. Clang -O2 folds none of these.
#include <array>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
static const std::vector<int> primes = {2, 3, 5, 7, 11, 13};
static const std::unordered_map<int, int> ports = {{80, 1}, {443, 2}, {22, 3}};
static const std::map<int, int> levels = {{10, 100}, {20, 200}, {30, 300}};
static const std::set<int> reserved = {4, 8, 15, 16, 23, 42};
static const std::string greeting = "a greeting long enough to live on the heap";
static std::vector<int> weights = {4, 5, 6}; // not const, but never changed
struct Matrix {
  std::vector<std::vector<int>> rows;
  Matrix(int n) { for (int i = 0; i < n; i++) { rows.emplace_back(); for (int j = 0; j < n; j++) rows[i].push_back(i * j + 1); } }
};
static const Matrix grid(4);
struct Node { int value; Node *next; };
struct List {
  Node *head = nullptr;
  List(int n) { for (int i = 0; i < n; i++) head = new Node{i * i, head}; }
  ~List() { while (head) { Node *n = head->next; delete head; head = n; } }
  int at(int i) const { Node *n = head; while (i--) n = n->next; return n->value; }
};
static const List squares(5);
__attribute__((noinline)) int f_vector() { return primes[3]; }
__attribute__((noinline)) int f_hash() { return ports.at(443); }
__attribute__((noinline)) int f_map() { return levels.find(20)->second; }
__attribute__((noinline)) int f_set() { return reserved.count(15); }
__attribute__((noinline)) int f_string() { return greeting[2] + (int)greeting.size(); }
__attribute__((noinline)) int f_nonconst() { return weights[0] + weights[1] + weights[2]; }
__attribute__((noinline)) int f_nested() { return grid.rows[2][3]; }
__attribute__((noinline)) int f_list() { return squares.at(1); }
__attribute__((noinline)) int f_runtime(int k) { auto i = levels.find(k); return i == levels.end() ? -1 : i->second; }
int main() {
  printf("%d %d %d %d %d %d %d %d\n", f_vector(), f_hash(), f_map(), f_set(), f_string(), f_nonconst(), f_nested(), f_list());
  for (int k = 0; k < 40; k += 5) printf("%d ", f_runtime(k));
  for (auto &[k, v] : levels) printf("%d=%d ", k, v);
  puts(greeting.c_str());
}
