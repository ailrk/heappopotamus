// One of each container and value of C++'s library, awkward ones too: read the same, whichever library it is built with
// (tests/cpp_values.py).
#include <cstdio>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>
struct Point { int x, y; };
struct Big { long n; char pad[392]; };      // four or five in a block of a queue's, or sixteen
struct ByRank { int rank; bool operator()(int a, int b) const { return rank * a < rank * b; } };    // an order with something in it
struct alignas(16) Wide { long a, b; };
namespace mine { template <typename T> struct list { T *next; long size; }; template <typename T> struct vector { T *__begin; long many; }; }
struct Tree { int n; std::map<int, Tree> below; };
struct All {
    std::string empty, brief, edge15, edge22, edge23, full, bytes;
    std::vector<int> none; std::vector<int> few; std::vector<std::vector<int>> nested; std::vector<bool> bits; std::vector<Point> points;
    std::list<int> nolist; std::list<std::string> words; std::deque<int> noqueue; std::deque<int> turned; std::deque<Big> bigs; std::deque<std::string> front;
    std::map<int, int> nomap; std::map<int, std::string> map; std::multimap<int, int> multi; std::set<unsigned> set; std::map<int, int, ByRank> ranked; std::map<int, Wide> wide;
    std::unordered_map<int, int> nohash; std::unordered_map<std::string, int> hash; std::unordered_set<long> hashset; std::unordered_multimap<int, int> hashmulti;
    std::optional<int> noopt, opt; std::optional<Point> optpoint; std::optional<std::string> opttext; std::optional<std::vector<int>> optlist;
    std::variant<int, std::string, Point> first, second, third; std::variant<std::monostate, int> blank;
    std::unique_ptr<Point> nouniq, uniq; std::unique_ptr<int[]> array; std::shared_ptr<Point> noshared, shared; std::weak_ptr<Point> weak; std::shared_ptr<std::string> taken;
    std::queue<int> queue; std::priority_queue<int> heap; std::pair<int, std::string> pair; std::map<std::string, std::vector<int>> lists; Tree tree;
    std::function<int(int)> nofn, fn; mine::list<int> mylist; mine::vector<int> myvector; long last;
};
All *all;
int main() {
    all = new All{};
    All &a = *all;
    a.brief = "short"; a.edge15 = std::string(15, 'a'); a.edge22 = std::string(22, 'b'); a.edge23 = std::string(23, 'c'); a.full = std::string(300, 'd'); a.bytes = "\xc3\xa9t\xc3\xa9";
    a.few = {1, 2}; a.few.reserve(100); a.nested = {{1, 2, 3, 4}, {}, {5}}; a.bits = {true, false, true}; for (int i = 0; i < 9; i++) a.points.push_back({i, -i});
    a.words = {"one", "two", "three", "four"};
    for (int i = 0; i < 3000; i++) a.turned.push_back(i);
    for (int i = 0; i < 2500; i++) a.turned.pop_front();
    for (int i = 0; i < 40; i++) a.bigs.push_back({i, {}});
    for (int i = 0; i < 21; i++) a.bigs.pop_front();
    a.front.push_front("b"); a.front.push_front("a"); a.front.push_back("c");
    for (int i = 0; i < 100; i++) a.map[i * 7 % 100] = "v" + std::to_string(i * 7 % 100);
    a.multi = {{1, 1}, {1, 2}, {0, 9}}; a.set = {30, 10, 20, 40}; a.ranked = std::map<int, int, ByRank>(ByRank{-1}); for (int i = 0; i < 5; i++) a.ranked[i] = i; a.wide[4] = {5, 6};
    a.hash["key"] = 5; a.hashset = {77}; a.hashmulti = {{3, 4}};
    a.opt = 0; a.optpoint = Point{1, 2}; a.opttext = "in it"; a.optlist = std::vector<int>{4, 5};
    a.first = 3; a.second = "text"; a.third = Point{7, 8};
    a.uniq = std::make_unique<Point>(Point{3, 4}); a.array = std::make_unique<int[]>(4); a.shared = std::make_shared<Point>(Point{5, 6}); a.weak = a.shared; a.taken.reset(new std::string("a text that was taken over"));
    a.queue.push(8); a.queue.push(9); a.heap.push(1); a.heap.push(5); a.pair = {6, "six"}; a.lists["l"] = {1, 2}; a.tree.n = 1; a.tree.below[2].n = 2; a.tree.below[2].below[3].n = 3;
    std::string held(40, 'e'); a.fn = [held](int x) { return x + (int)held.size(); };
    a.last = 99;
    printf("ready %d\n", a.fn(2)); fflush(stdout);
    for (;;) sleep(1);
}
