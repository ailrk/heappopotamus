"""as tests/chosen.c, in Python"""
import time


class Leaf:
    __slots__ = ("id", "twice")

    def __init__(self, i):
        self.id, self.twice = i, 2 * i


class Hub:
    __slots__ = ("id", "first", "again", "second", "turning")


class Owner:
    __slots__ = ("id", "hub")

    def __init__(self, i, hub):
        self.id, self.hub = i, hub


leaves = tuple(Leaf(i) for i in range(9))
hub = Hub()
hub.id, hub.first, hub.again, hub.second, hub.turning = 77, leaves[1], leaves[1], leaves[2], leaves[3]
owners = tuple(Owner(100 + i, hub if i < 2 else None) for i in range(3))
del hub
n = 0
while True:
    owners[0].hub.turning = leaves[3 + n % 6]
    n += 1
    time.sleep(1)
