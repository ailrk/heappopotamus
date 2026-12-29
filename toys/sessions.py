"""sessions.py: 300 sessions that stay, and have a number; two more values of each are others all the time (tests/places.py)"""
import time


class Session:
    def __init__(self, number):
        self.number = number
        self.seen = number * 1.5
        self.sent = number * 977


sessions = [Session(100000 + i) for i in range(300)]
while True:
    time.sleep(0.02)
    for one in sessions:
        one.seen = time.time() + one.number / 7
        one.sent += one.number % 991 + 1
