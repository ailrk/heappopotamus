// A C++ program whose texts are in things of its own and of its library, for tests/whose.py: a place in one is told by the field
// as its writer knows it. All short enough to be kept in the std::string itself.
#include <cstdio>
#include <string>
#include <unistd.h>
struct Animal {
    virtual ~Animal() = default;
    long legs = 4;
    std::string name;
};
struct Dog : Animal {
    char chip[24];
    struct {
        char code[16];
    };
    union {
        long number;
        char either[16];
    };
    union {
        double weight;
        char words[24];
    } said;
};
template <class T, class Another> struct Box {
    long count;
    T value;
    Another more;
};
struct Kennel {
    Dog *dog;
    Box<std::string, std::string> *box;
};
Kennel *kennel;
int main() {
    kennel = new Kennel{new Dog, new Box<std::string, std::string>{7, "quartz-value", "quartz-more"}};
    kennel->dog->name = "quartz-name";
    snprintf(kennel->dog->chip, sizeof kennel->dog->chip, "quartz-chip");
    snprintf(kennel->dog->code, sizeof kennel->dog->code, "quartz-code");
    snprintf(kennel->dog->either, sizeof kennel->dog->either, "quartz-either");
    snprintf(kennel->dog->said.words, sizeof kennel->dog->said.words, "quartz-words");
    for (;;)
        sleep(1);
}
