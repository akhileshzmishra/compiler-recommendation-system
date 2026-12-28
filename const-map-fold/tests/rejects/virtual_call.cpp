#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; struct A { virtual void f(const int &) {} }; struct B : A { void f(const int &x) override { const_cast<int &>(x) = 5; } }; void act() { B b; A &a = b; a.f(m.at(1)); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
