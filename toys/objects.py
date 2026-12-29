"""Objects of several kinds that stay as they are, for tests/objects_at.py: each word of one is that one's."""
import time


class Order:
    def __init__(self, n):
        self.number, self.name, self.price = n, "name %d" % n, 1.5


class Slotted:
    __slots__ = ("a", "b")

    def __init__(self):
        self.a, self.b = "x%d" % id(self), [1, 2]


orders = [Order(i) for i in range(1700)]
slotted = [Slotted() for i in range(1000)]
slotted[0].a = "only one says " + "this".lower()
orders[0].price = float("1234.5678")
tuples = [(i, str(i), [i]) for i in range(1000)]
sets = [set(range(i, i + 20)) for i in range(100)]
big = [b"x" * 100000, list(range(50000)), "€" * 9000]
while True:
    time.sleep(1000)
