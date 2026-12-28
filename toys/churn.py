# four threads that replace objects without a pause: tests/moment.py. All that is in one says its number, and its class
import sys, threading

sys.setswitchinterval(0.0005)


class Session:
    def __init__(self, n):
        self.num = n
        self.name = "s%d" % n
        self.half = n + 0.5
        self.pair = (n, "p%d" % n)


class Slotted:
    __slots__ = ("num", "name", "half")

    def __init__(self, n):
        self.num = n
        self.name = "l%d" % n
        self.half = n + 0.5


class Loose:
    def __init__(self, n):
        self.__dict__ = {"num": n, "name": "o%d" % n, "half": n + 0.5}


def churn(first):
    kept = [None] * 10000
    n = first
    while True:
        for i in range(len(kept)):
            n += 1
            kept[i] = (Session, Slotted, Loose)[i % 3](n)


for k in range(1, 5):
    threading.Thread(target=churn, args=(k * 100000000,)).start()
