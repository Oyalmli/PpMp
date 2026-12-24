#!/usr/bin/env python3
"""Checks examples/klokkekabal_pappa.ppmp against a second version of it.

    python3 tests/klokkekabal_pappa.py [seeds]

This one is written from the rules of the game, without any of what makes the example fast.
For each seed both must print the same, interpreted and compiled with one thread at a time
and with many. The example plays a hundred million decks, which takes too long here, so this
plays fewer. One more deck lies in order, since no other one ever comes out. The two lines
about the time are different each time, but must fit each other and how long it really took.
"""
import concurrent.futures
import math
import os
import re
import subprocess
import sys
import tempfile
import time

from klokkekabal import PPMP, ROOT, Random

SOURCE = os.path.join(ROOT, "examples", "klokkekabal_pappa.ppmp")
SIZES = 3, 13, 50  # rounds, threads in each and decks for each thread
WORD = 2**64 - 1
LOW = 2**62 - 1
BITS = 56  # in each random number
# One random number is enough for the cards from the first one down to the second one.
PARTS = [(51, 44), (43, 35), (34, 26), (25, 16), (15, 1)]


class Shuffler:
    """SplitMix64 with 62 bits."""

    def __init__(self, seed):
        self.state = Random(seed).below(LOW)

    def draw(self):
        self.state = z = self.state + 0x9E3779B97F4A7C15 & LOW
        z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9 & LOW
        z = (z ^ z >> 27) * 0x94D049BB133111EB & LOW
        return (z ^ z >> 31) & 2**BITS - 1

    def shuffle(self, deck):
        for first, last in PARTS:
            ways = math.prod(range(last + 1, first + 2))
            while True:
                # The number is one of 2^BITS, and `way` says which part of them it is in.
                way, rest = divmod(self.draw() * ways, 2**BITS)
                if rest >= 2**BITS % ways:
                    break
            for i in range(first, last - 1, -1):
                ways //= i + 1
                j, way = divmod(way, ways)
                deck[i], deck[j] = deck[j], deck[i]


def play(deck):
    """The points. A card is the number of its place."""
    hand, points, turned = list(deck), 0, 0
    while hand:
        places = {place: [] for place in range(1, 14)}  # those that are not done
        while hand and places:
            for place in list(places):
                if not hand:
                    break
                card = hand.pop(0)
                turned += 1
                if card == place:
                    points += 1
                    hand += places.pop(place)
                else:
                    places[place].append(card)
    assert turned <= 316, turned  # the example has room for that many
    return points


def threads(rng, n):
    """What the random numbers of each thread begin with, see ppmp_thread_rng."""
    seed = rng.draw()
    return [Random(seed ^ i * 0xD6E8FEB86659FD93 & WORD).draw() for i in range(n)]


def game(seed, sizes, shuffled=True):
    rounds, players, each = sizes
    main, best, out, count = Random(seed), 0, [], [0] * 53
    for own_seed in [s for _ in range(rounds) for s in threads(main, players)]:
        shuffler, deck = Shuffler(own_seed), [i % 13 + 1 for i in range(52)]
        for _ in range(each):
            if shuffled:
                shuffler.shuffle(deck)
            points = play(deck)
            count[points] += 1
            if points > best:
                best = points
                lines = [deck[:14], deck[14:27], deck[27:40], deck[40:]]
                cards = ",\n\t".join(",".join(map(str, line)) for line in lines)
                out.append(f"0: max poeng:      {points}\nint [] testStokk = {{{cards}}};\n")
    out.append("\n")
    decks = math.prod(sizes)
    for points in range(53):
        share = (2 * count[points] * 10**10 + decks) // (2 * decks)
        out.append(f"{points}\t{count[points]}\t{share // 10**10}.{share % 10**10:010}\t{decks}\n")
    out.append(f"\nKjøring:           0\nAntall trader:     {players}\n")
    return "".join(out).encode()


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 60
    with open(SOURCE) as file:
        source = file.read()

    def changed(sizes, play="'shuffle 'play"):
        text = source
        for name, n in zip(("rounds", "threads", "decks"), sizes):
            text, found = re.subn(rf"'{name}\{{\d+\}}", f"'{name}{{{n}}}", text)
            assert found == 1
        assert text.count("1+ 'shuffle 'play") == 1
        return text.replace("1+ 'shuffle 'play", "1+ " + play)

    with tempfile.TemporaryDirectory() as tmp, concurrent.futures.ThreadPoolExecutor(4) as pool:

        def programs(name, text):
            path = os.path.join(tmp, name)
            with open(path + ".ppmp", "w") as file:
                file.write(text)
            subprocess.run([PPMP, "build", path + ".ppmp", "-o", path], check=True)
            return [PPMP, "run", path + ".ppmp"], [path], [path, "--threads", "1"]

        def right(command, seed, want, decks):
            start = time.monotonic()
            out = subprocess.run(command + ["--seed", str(seed)], capture_output=True, timeout=60).stdout
            took = time.monotonic() - start
            end = re.fullmatch(rb"Timing:            (\d+\.\d\d)\nPr\. sek:           (\d+\.\d\d)\n", out[len(want):])
            if not out.startswith(want) or not end:
                return False
            seconds, speed = map(float, end.groups())
            return seconds < took + 0.01 and abs(decks / speed - seconds) < 0.006

        def check(commands, seed, want, decks):
            return [seed for command in commands if not right(command, seed, want, decks)]

        fewer = programs("fewer", changed(SIZES))
        wrong = [seed for bad in pool.map(lambda seed: check(fewer, seed, game(seed, SIZES), math.prod(SIZES)), range(seeds)) for seed in bad]
        want = game(0, (2, 3, 4), shuffled=False)
        assert b"max poeng:      52" in want
        comes_out = not check(programs("in_order", changed((2, 3, 4), "'play")), 0, want, 24)
    print(f"klokkekabal_pappa: {seeds} seeds, {len(wrong)} wrong" + (f", such as {wrong[0]}" if wrong else "")
          + ("" if comes_out else ", and the deck in order is wrong"))
    sys.exit(bool(wrong) or not comes_out)


if __name__ == "__main__":
    main()
