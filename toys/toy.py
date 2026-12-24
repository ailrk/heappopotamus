"""A Python program with a heap worth looking at: ints (small and big), floats, strings (ASCII and
not), bytes, tuples, lists, dicts, sets and objects of a class of its own, all kept alive. Run it as
`PYTHONMALLOC=malloc heappopotamus ... python3 toys/toy.py`, so each object is one of malloc's chunks."""
import time


class Person:
    def __init__(self, name, age):
        self.name = name
        self.age = age
        self.friends = []


people = [Person("person-%d" % i, 20 + i % 50) for i in range(300)]
for i, p in enumerate(people):
    p.friends.append(people[(i * 7) % len(people)])
numbers = [i * 1000003 for i in range(200)]
big = [2**100 + i for i in range(20)]
floats = [i / 7 for i in range(100)]
names = {"key-%d" % i: i for i in range(100)}
words = ("héllo", "wörld", "naïve", "ascii")
blobs = [bytes(range(i % 32, i % 32 + 24)) for i in range(50)]
pairs = [(i, str(i)) for i in range(100)]
seen = {i * 3 for i in range(100)}

while True:
    time.sleep(1)
