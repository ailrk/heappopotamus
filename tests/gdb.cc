// A type in a namespace, which the map calls `Order<long>` and gdb `shop::Order<long>` (tests/gdb.py). 500 of them, 20 ms apart
#include <cstdlib>
#include <unistd.h>

namespace shop {
template <class K> struct Order {
    K key;
    Order *next;
};
} // namespace shop

static shop::Order<long> *all;

__attribute__((noinline)) static shop::Order<long> *order_new(long key) {
    auto *o = new shop::Order<long>{ key, all };
    all = o;
    return o;
}

int main() {
    for (long i = 0;; i++) {
        if (i < 500)
            order_new(i);
        free(malloc(24));
        usleep(20000);
    }
}
