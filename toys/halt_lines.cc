// halt_lines LIBRARY FILE: allocates from known lines, over and over; from LIBRARY's (toys/halt_lines_lib.c), too, once FILE is there.
// For tests/halt_lines.py, which halts it at the lines marked `at:`
#include <dlfcn.h>
#include <map>
#include <memory>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <vector>
#include <cstdio>
#include <cstdlib>

#define NOINLINE __attribute__((noinline))
#define NO_TAIL  __asm__ volatile("" : : : "memory")

static void *volatile sink;

NOINLINE static void *my_alloc(size_t size) { // at: wrapper_head
    void *p = malloc(size); // at: wrapper
    if (!p)
        abort();
    return p; // at: wrapper_end
}

struct Order {
    int id;
    std::string name;
};

NOINLINE static Order *order_new(int id) { // at: maker_head
    Order *o = (Order *)calloc(1, sizeof(Order)); // at: maker
    o->id = id;
    return o; // at: maker_end
}

__attribute__((always_inline)) static inline void *put_in(size_t size) {
    return realloc(0, size); // at: inlined
}

NOINLINE static void by_wrapper() {
    sink = my_alloc(101); // at: by_wrapper
    free(sink);
    NO_TAIL;
}

NOINLINE static void by_maker() {
    Order *o = order_new(3); // at: by_maker
    sink = o;
    free(o);
    NO_TAIL;
}

NOINLINE static void one() {
    sink = put_in(201); // at: one
    free(sink);
    NO_TAIL;
}

NOINLINE static void two() {
    sink = put_in(202); // at: two
    free(sink);
    NO_TAIL;
}

NOINLINE static void library_too() {
    std::vector<int> v;
    v.push_back(1); // at: vector
    sink = v.data(); // (or clang does without the vector)
    std::map<int, std::string> m;
    m[3] = "x"; // at: map
    std::unordered_map<std::string, Order> u;
    u["a name that is longer than the small one"] = Order(); // at: hash
    std::vector<std::shared_ptr<Order>> s;
    s.push_back(std::make_shared<Order>()); // at: shared
    NO_TAIL;
}

NOINLINE static void never() {
    sink = malloc(7); // at: never
}

int main(int c, char **v) {
    void (*later)(void) = 0;
    if (c == 9)
        never();
    // at: comment
    for (;;) {
        by_wrapper(); // at: main_calls
        by_maker();
        one();
        two();
        library_too();
        if (!later && c > 2 && access(v[2], F_OK) == 0) {
            void *lib = dlopen(v[1], RTLD_NOW);
            later = lib ? (void (*)(void))dlsym(lib, "later") : 0;
        }
        if (later)
            later();
        usleep(20000);
    }
}
