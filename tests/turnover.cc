/* 2,500 orders, each replaced by a new one twenty times a second: whoever reads their list has old pointers to most of them */
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

struct Order {
    int number;
    double price;
    std::string who;
};
struct Shop {
    std::vector<Order *> orders;
};

__attribute__((noinline)) Order *order_new(int n) {
    return new Order{ n, n * 1.5, "a customer with a long name" };
}

int main() {
    static Shop shop;
    for (int i = 0; i < 2500; i++)
        shop.orders.push_back(order_new(i));
    std::thread([] {
        for (int i = 0;; i = (i + 1) % 2500) {
            delete shop.orders[i];
            shop.orders[i] = order_new(i);
            if (i % 50 == 0)
                usleep(1000);
        }
    }).detach();
    sleep(60);
}
