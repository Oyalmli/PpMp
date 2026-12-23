#!/usr/bin/env python3
"""Checks examples/klokkekabal.ppmp against a second version of it.

    python3 tests/klokkekabal.py [seeds]

This one is written from the rules of the game, and from the specification for the
random numbers. For each seed both must print the same, interpreted and compiled.
"""
import concurrent.futures
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PPMP = os.path.join(ROOT, "ppmp")
SOURCE = os.path.join(ROOT, "examples", "klokkekabal.ppmp")
WORD = 2**64 - 1
KING = 13
# Each row of the clock: how many spaces, then an hour, and so on. The kings are hour 13.
ROWS = [(19, 12), (10, 11, 11, 1), (4, 10, 23, 2), (2, 9, 10, KING, 10, 3), (4, 8, 23, 4), (10, 7, 11, 5), (19, 6)]


class Random:
    """SplitMix64."""

    def __init__(self, seed):
        self.state = seed

    def draw(self):
        self.state = (self.state + 0x9E3779B97F4A7C15) & WORD
        z = self.state
        z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9 & WORD
        z = (z ^ z >> 27) * 0x94D049BB133111EB & WORD
        return z ^ z >> 31

    def below(self, n):
        bits = (n - 1).bit_length()
        while bits:
            x = self.draw() & (1 << bits) - 1
            if x < n:
                return x
        return 0


def picture(card):
    rank, suit = card % 13 + 1, card // 13
    knight = rank > 11  # there is one between the jack and the queen
    return chr((0x1F0A0, 0x1F0B0, 0x1F0C0, 0x1F0D0)[suit] + rank + knight)


def play(deck):
    piles = {hour: deck[4 * hour - 4:4 * hour] for hour in range(1, 14)}
    turned, hour = 0, KING
    while piles[hour]:
        hour = piles[hour].pop(0) % 13 + 1
        turned += 1
    assert hour == KING
    return turned


def clock(deck):
    pile = lambda hour: " ".join(picture(card) for card in deck[4 * hour - 4:4 * hour])
    return "\n\n".join("".join(" " * row[i] + pile(row[i + 1]) for i in range(0, len(row), 2)) for row in ROWS)


def game(seed):
    random, deck, best, number, out = Random(seed), list(range(52)), 0, 0, []
    while best < 52:
        number += 1
        for i in range(51, 0, -1):
            j = random.below(i + 1)
            deck[i], deck[j] = deck[j], deck[i]
        turned = play(deck)
        if turned > best:
            best = turned
            out.append(f"Deck {number}: {turned} of 52 cards turned\n\n{clock(deck)}\n\n\n")
    return "".join(out).encode()


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    with tempfile.TemporaryDirectory() as tmp, concurrent.futures.ThreadPoolExecutor(4) as pool:
        built = os.path.join(tmp, "klokkekabal")
        subprocess.run([PPMP, "build", SOURCE, "-o", built], check=True)

        def check(seed):
            want = game(seed)
            return [seed for command in ([PPMP, "run", SOURCE], [built])
                    if subprocess.run(command + ["--seed", str(seed)], capture_output=True, timeout=60).stdout != want]

        wrong = [seed for bad in pool.map(check, range(seeds)) for seed in bad]
    print(f"klokkekabal: {seeds} seeds, {len(wrong)} wrong" + (f", such as {wrong[0]}" if wrong else ""))
    sys.exit(bool(wrong))


if __name__ == "__main__":
    main()
