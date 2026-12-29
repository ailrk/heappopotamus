// hens.rs' half in C++: a list and a vector that Rust's code asked for
#include <vector>
#include <string>
#include <list>
struct Hen { int id; double weight; };
static std::vector<Hen> hens; static std::list<Hen> loose;
extern "C" void hatch(int n) { hens.reserve(n); for (int i = 0; i < n; i++) { hens.push_back({i, i * 2.0}); loose.push_back({i, 1.0}); } }
