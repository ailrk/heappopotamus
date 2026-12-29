"""tests/replaced.c in Python: `new ASK DID`, `place ASK DID`"""
import os, sys


class Inner:
    __slots__ = ("num", "text")


class Session:
    __slots__ = ("num", "name", "inner", "again")


n, ring = 100000000, [None] * 40


def say(s):
    global n
    n += 1
    s.num = s.again = n
    s.name = "e%d" % n
    s.inner = Inner()
    s.inner.num, s.inner.text = n, "i%d" % n
    return s


ask, did = os.open(sys.argv[2], os.O_RDWR), os.open(sys.argv[3], os.O_RDWR)
for i in range(40):
    ring[i] = say(Session())
while os.read(ask, 1):
    for i in range(40):
        if sys.argv[1] == "place":
            say(ring[i])
        else:
            ring[i] = None
            ring[i] = say(Session())
    os.write(did, b"x")
