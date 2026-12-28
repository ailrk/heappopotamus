// Known numbers of what a C++ program has on the heap: its classes and its library's containers (tests/cpp_types.py).
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <variant>
#include <vector>
namespace zoo {
struct Animal { virtual ~Animal() = default; virtual int legs() const = 0; int age = 3; };
struct Dog : Animal { std::string name; long weight; Dog(int i) : name("dog-number-" + std::to_string(i) + "-long"), weight(i) {} int legs() const override { return 4; } };
struct Bird : Animal { int wings[6] = {1, 2, 3, 4, 5, 6}; int legs() const override { return 2; } };
struct Named { virtual ~Named() = default; long tag = 77; };
struct Parrot : Bird, Named { std::string word = "a word long enough for the heap"; };
}
struct Person { std::string name; int age; std::optional<std::string> nick; std::unique_ptr<Person> friend_; std::vector<std::string> tags; };
struct Account { long id; std::shared_ptr<Person> owner; std::vector<long> log; };
using Shape = std::variant<double, std::string, std::pair<int, int>>;
// classes that share a name, or all but what their template is made for: which one an object is, only its functions say
namespace day { struct Shift { virtual ~Shift() = default; virtual int f() { return 1; } long hours = 1; }; }
namespace night { struct Shift { virtual ~Shift() = default; virtual int f() { return 2; } long hours = 1; char *who = nullptr; long more[4] = {}; }; }
namespace { struct Hidden { virtual ~Hidden() = default; virtual int f() { return 3; } int a[5] = {}; }; }
template <typename T> struct Crate { virtual ~Crate() = default; virtual T get() { return v; } T v{}; long pad[6] = {}; };
struct Base { virtual ~Base() = default; long b = 5; };
struct Left : virtual Base { long l = 6; virtual int g() { return 1; } };
struct Right : virtual Base { long r = 7; virtual int h() { return 1; } };
struct Both : Left, Right { long both[5] = {}; };
struct Item { virtual ~Item() = default; long n[2] = {}; };
struct Seat { long row, place; };
struct Hall { std::list<Seat *> seats; };    // the last node of its list leads back to its first bytes
struct Rows { std::vector<Seat> seats; std::deque<Seat *> queue; std::map<int, Seat *> none;
              std::map<std::string, int> ages; std::set<std::string> words; std::unordered_map<int, std::string> two; std::list<long> last; };
std::vector<void *> kept;
template <typename T> T *keep(T *p) { kept.push_back((void *)p); return p; }
std::vector<Item> items;
std::vector<Hall *> halls;
Rows *rows;
std::map<std::string, Person> shop;
std::unordered_map<int, std::shared_ptr<Account>> accounts;
int main() {
    std::vector<std::unique_ptr<zoo::Animal>> animals;
    std::vector<zoo::Named *> named;
    for (int i = 0; i < 300; i++) {
        Person p{"person-with-a-long-name-" + std::to_string(i), 20 + i % 50, {}, nullptr, {}};
        if (i % 2 == 0) p.nick = "nick-" + std::to_string(i);
        if (i % 3 == 0) p.friend_ = std::make_unique<Person>(Person{"friend-" + std::to_string(i), i, {}, nullptr, {}});
        for (int k = 0; k < i % 3; k++) p.tags.push_back("tag-" + std::to_string(k));
        shop.emplace("key-" + std::to_string(i), std::move(p));
    }
    for (int i = 0; i < 150; i++)
        if (i % 3) animals.push_back(std::make_unique<zoo::Dog>(i)); else animals.push_back(std::make_unique<zoo::Bird>());
    for (int i = 0; i < 25; i++) named.push_back(new zoo::Parrot);
    for (int i = 0; i < 80; i++) {
        auto a = std::make_shared<Account>(Account{i, std::make_shared<Person>(Person{"owner-" + std::to_string(i), 40, {}, nullptr, {}}), {}});
        for (long k = 0; k < i; k++) a->log.push_back(k);
        accounts[i] = a;
    }
    std::vector<Shape> shapes;
    for (int i = 0; i < 400; i++) if (i % 3 == 0) shapes.push_back(i * 1.5); else if (i % 3 == 1) shapes.push_back("shape-" + std::to_string(i)); else shapes.push_back(std::pair(i, 2));
    std::list<long> list; std::set<std::string> set; std::deque<std::pair<int, std::string>> queue;
    for (int i = 0; i < 90; i++) { list.push_back(i); set.insert("word-" + std::to_string(i)); queue.emplace_back(i, "job-" + std::to_string(i)); }
    std::vector<std::function<int(int)>> calls;
    for (int i = 0; i < 40; i++) { std::string s = "closure-" + std::to_string(i); calls.push_back([s, i](int x) { return x + i + (int)s.size(); }); }
    for (int i = 0; i < 7; i++) keep(new day::Shift);
    for (int i = 0; i < 11; i++) keep(new night::Shift);
    for (int i = 0; i < 13; i++) keep(new Hidden);
    for (int i = 0; i < 17; i++) keep(new Crate<double>);
    for (int i = 0; i < 19; i++) keep(new Crate<long>);
    for (int i = 0; i < 5; i++) keep(new Both);
    for (int i = 0; i < 4; i++) keep(new (malloc(sizeof(Item) + 40)) Item);    // one, and what follows isn't known
    items.resize(6);
    items.pop_back();
    for (int i = 0; i < 3; i++) {
        halls.push_back(new Hall);
        for (int k = 0; k < 12; k++) halls.back()->seats.push_back(new Seat{i, k});
    }
    rows = new Rows;
    rows->seats.reserve(50);
    for (int i = 0; i < 40; i++) rows->ages["key-" + std::to_string(i)] = i;
    rows->words = {"d", "b"};
    rows->two[7] = "seven";
    rows->last = {1, 2, 3};
    for (int i = 0; i < 20; i++) rows->seats.push_back({i, 1});
    for (int i = 0; i < 200; i++) rows->queue.push_back(new Seat{i, 2});
    for (int i = 0; i < 70; i++) { delete rows->queue.front(); rows->queue.pop_front(); }
    printf("ready %d\n", calls[3](1)); fflush(stdout);
    for (;;) { sleep(1); __asm__ volatile("" : : "r"(&animals), "r"(&named), "r"(&shapes), "r"(&list), "r"(&set), "r"(&queue) : "memory"); }
}
