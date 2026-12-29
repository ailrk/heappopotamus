"""orders.py: as toys/orders.c, in Python: 3,000 orders, each with a number of its own. Every fifth of a second the five oldest are let go and
five made, which get their places, and one is written (tests/boxes.py)"""
import time


class Order:
    def __init__(self, number):
        self.number = number
        self.buyer = f"buyer {number % 97}"
        self.cents = number * 7919 % 5000
        self.state = 0


orders = {number: Order(number) for number in range(100000, 103000)}
after = 103000
while True:
    time.sleep(0.2)
    for k in range(5):
        del orders[after - 3000 + k]
    for k in range(5):
        orders[after + k] = Order(after + k)
    orders[after - 1500].state = after
    after += 5
