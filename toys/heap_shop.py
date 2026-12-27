"""A module of toys/heap.py's own."""


class Order:
    def __init__(self, i):
        self.lines = {"line %d" % k: i * k + 0.25 for k in range(3)}


class Wide:
    def __init__(self):
        self.data = b"x" * 3_000_000
        self.numbers = [i + 0.125 for i in range(100_000)]
