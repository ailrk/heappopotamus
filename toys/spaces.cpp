// Types of one name and one size in several namespaces and in a class, which are not the same (tests/spaces.py)
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <vector>

namespace a {
struct Item {
    int x;
    float y;
};
enum class Kind {
    On,
    Off
};
struct Box { // (it reads as b's does, and has another Item)
    Item *in;
    Kind kind;
};
} // namespace a
namespace b {
struct Item {
    float y;
    int x;
};
enum class Kind {
    Red,
    Blue
};
struct Box {
    Item *in;
    Kind kind;
};
} // namespace b
struct Outer {
    struct Item {
        double z;
    };
    Item *in;
};
a::Item *one;
b::Item *other;
Outer *outer;
a::Box *box;
b::Box *crate;
std::vector<a::Item> items;
std::vector<b::Item> others;
char32_t *four; // (and texts of wide letters)
char16_t *two;

int main() {
    one = new a::Item{ 11, 1.5f };
    other = new b::Item{ 2.5f, 22 };
    outer = new Outer{ new Outer::Item{ 9.25 } };
    box = new a::Box{ new a::Item{ 12, 3.5f }, a::Kind::Off };
    crate = new b::Box{ new b::Item{ 4.5f, 23 }, b::Kind::Blue };
    items = { { 13, 5.5f }, { 14, 6.5f } };
    others = { { 7.5f, 24 }, { 8.5f, 25 }, { 9.5f, 26 } };
    four = (char32_t *)memcpy(new char32_t[8], U"h\u00e9l\U0001F600o", 24);
    two = (char16_t *)memcpy(new char16_t[9], u"tw\u00f6 \U0001F600!", 16);
    printf("%p %p %p %p %p\n", (void *)one, (void *)other, (void *)outer, (void *)box, (void *)crate);
    for (;;)
        sleep(1);
}
