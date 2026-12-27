"""A Python heap whose numbers are known: so many objects of each class, all in use (tests/py_types.py has the same
numbers). With "leak" five more boxes ten times a second.

    python3 toys/heap.py [leak]"""
import sys
import time

import heap_shop


class Address:
    def __init__(self, street):
        self.street = street


class Person:
    def __init__(self, i):
        self.name = "person %d" % i
        self.age = 1000 + i
        self.address = Address("street %d" % i)


class Slotted:
    __slots__ = ("a", "b")

    def __init__(self, i):
        self.a = i + 0.5
        self.b = "s%d" % i


class Box:
    def __init__(self, i):
        self.items = ["thing %d %d" % (i, k) for k in range(100)]


people = [Person(i) for i in range(3000)]
slotted = [Slotted(i) for i in range(5000)]
boxes = [Box(i) for i in range(40)]
orders = [heap_shop.Order(i) for i in range(700)]
# a class of the same name in another place, freed objects among the others, and more than fits a pool
gone = [Person(i) for i in range(2000)]
del gone[::2], gone
wide = heap_shop.Wide()
print("ready", flush=True)
leak = []
while True:
    if "leak" in sys.argv[1:]:
        leak.extend(Box(i) for i in range(5))
        time.sleep(0.1)
    else:
        time.sleep(1)
