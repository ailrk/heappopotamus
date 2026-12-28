// objects FILE: what a box of a type opens on, in C++. It writes down each object itself: its type, where it is, its value
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>
struct Animal {
    long id;
    virtual ~Animal() {}
};
struct Dog : Animal {
    std::string name;
    double weight;
};
struct Seat {
    int row, number;
    std::optional<std::string> who;
};
union Either {
    unsigned whole;
    float part;
};
struct Reading {
    long at;
    Either value;
};
int main(int argc, char **argv) {
    static std::vector<std::unique_ptr<Animal>> zoo;
    static std::map<int, std::string> names;
    static std::vector<Seat *> seats;
    static Reading *reading = new Reading{ 77, { 0x3f800000 } };
    for (int i = 0; i < 5; i++) {
        auto dog = std::make_unique<Dog>();
        dog->id = 100 + i;
        dog->name = "dog-" + std::to_string(i);
        dog->weight = i + 0.5;
        zoo.push_back(std::move(dog));
        names[i * 10] = "name-" + std::to_string(i);
        seats.push_back(new Seat{ i, 7, {} });
        if (i % 2)
            seats.back()->who = "guest-" + std::to_string(i);
    }
    FILE *truth = argc > 1 ? fopen(argv[1], "w") : stdout;
    for (auto &a : zoo) {
        auto *dog = static_cast<Dog *>(a.get());
        fprintf(truth, "Dog\t%p\t%ld\t\"%s\"\t%.1f\n", (void *)dog, dog->id, dog->name.c_str(), dog->weight);
    }
    /* (a node: its entry lies behind its colour and three pointers) */
    for (auto &n : names)
        fprintf(truth, "int -> std::string in a map\t%p\t%d\t\"%s\"\n", (void *)((char *)&n - 32), n.first,
                n.second.c_str());
    for (Seat *s : seats)
        fprintf(truth, s->who ? "Seat\t%p\t%d\t%d\t\"%s\"\n" : "Seat\t%p\t%d\t%d\tnone\n", (void *)s, s->row, s->number,
                s->who ? s->who->c_str() : "");
    fprintf(truth, "Reading\t%p\t%ld\tone of 2, not read\n", (void *)reading, reading->at);
    fclose(truth);
    for (;;)
        pause();
}
