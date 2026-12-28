// how tight things lie, told by the program itself: each object's type, address and size go to the file it is given, and
// tests/tight.py compares. Made with new, in a std::vector, a std::list and by make_shared, others between them
#include <cstdio>
#include <list>
#include <memory>
#include <unistd.h>
#include <vector>
struct Coin {
    long worth;
    Coin *next;
};
struct Purse {
    char owner[40];
    Coin *first;
    Purse *next;
};
class Shape {
  public:
    virtual ~Shape() {}
    long corners = 0;
};
class Square : public Shape {
  public:
    double side = 1;
    Square *next = nullptr;
    long more[5] = {};
};
Coin *coins;
Purse *purses;
Square *squares;
std::vector<Purse *> all;
int main(int argc, char **argv) {
    FILE *f = fopen(argc > 1 ? argv[1] : "/dev/null", "w");
    for (long i = 0; i < 300; i++) {
        Coin *c = new Coin{i, coins};
        coins = c;
        fprintf(f, "Coin %p %zu\n", (void *)c, sizeof *c);
        if (i % 3 == 0) {
            Purse *p = new Purse{"somebody", c, purses};
            purses = p;
            all.push_back(p);
            fprintf(f, "Purse %p %zu\n", (void *)p, sizeof *p);
        }
        if (i % 5 == 0) {
            Square *s = new Square();
            s->next = squares;
            squares = s;
            fprintf(f, "Square %p %zu\n", (void *)s, sizeof *s);
        }
    }
    fclose(f);
    sleep(600);
    return (int)all.size();
}
