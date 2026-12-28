// A C++ program with a heap worth looking at, for heappopotamus's debug info support: objects made
// with new, linked and in a std::vector, a global that leads to them.
#include <cstdio>
#include <string>
#include <variant>
#include <vector>
#include <unistd.h>
struct Account {
    long id;
    double balance;
    char owner[16];
    Account *next;
};
class Bank {
  public:
    std::vector<Account *> accounts;
    Account *first = nullptr;
    long total = 0;
};
// a base class of 8 bytes, and one made of it that is a whole number of times as big: a pointer to a Runner leads to one object
struct Runner {
    virtual ~Runner() = default;
};
struct Relay : Runner {
    Runner *next = nullptr;
    long laps[38] = {};
};
Runner *runner;
// a list called as Rust's is, and not built as that
template <typename T> struct Vec {
    T *data;
    int len, room;
};
struct Seat {
    long row, place;
};
Vec<Seat> *seats;
// a number, a text or a pair: the first is not what is in it
struct Ticket {
    long number;
    std::variant<double, std::string, std::pair<int, int>> what;
};
Ticket *ticket;
Bank *bank;
__attribute__((noinline)) Runner *make_runner() { return new Relay(); }
int main() {
    runner = make_runner();
    seats = new Vec<Seat>{new Seat[6]{{1, 2}, {3, 4}}, 2, 6};
    ticket = new Ticket{77, std::string("a seat")};
    bank = new Bank();
    for (long i = 0; i < 500; i++) {
        Account *a = new Account();
        a->id = i;
        a->balance = i * 1.5;
        snprintf(a->owner, sizeof a->owner, "owner-%ld", i);
        a->next = bank->first;
        bank->first = a;
        bank->accounts.push_back(a);
        bank->total++;
    }
    for (;;) sleep(1);
}
