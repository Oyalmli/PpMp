import sys
from collections import Counter
from itertools import islice


def random_numbers():
    s = 42
    while True:
        s = (s * 1103515245 + 12345) % 2147483648
        yield s // 1000


def words():
    counts = Counter()
    for line in sys.stdin:
        counts.update(line.split())
    print(len(counts))
    print(max(counts.values()))


def sort():
    a = sorted(islice(random_numbers(), 3_000_000))
    print(sum(x * (i % 7) for i, x in enumerate(a)))


def queens(n=12):
    cols, up, down = set(), set(), set()

    def place(r):
        if r == n:
            return 1
        count = 0
        for c in range(n):
            if c in cols or r + c in up or r - c in down:
                continue
            cols.add(c); up.add(r + c); down.add(r - c)
            count += place(r + 1)
            cols.remove(c); up.remove(r + c); down.remove(r - c)
        return count

    print(place(0))


def floyd(n=400):
    d = [[(i * n + j) * 7919 % 1009 + 1 for j in range(n)] for i in range(n)]
    for k in range(n):
        for i in range(n):
            first = d[i][k]
            for j in range(n):
                if first + d[k][j] < d[i][j]:
                    d[i][j] = first + d[k][j]
    print(sum(map(sum, d)))


def life(n=16384):
    a = [x % 3 == 0 for x in islice(random_numbers(), n)]
    for _ in range(400):
        near = [a[i - 129] + a[i - 128] + a[i - 127] + a[i - 1]
                + a[(i + 1) % n] + a[(i + 127) % n] + a[(i + 128) % n] + a[(i + 129) % n] for i in range(n)]
        a = [c == 3 or (c == 2 and alive) for c, alive in zip(near, a)]
    print(sum(a))


def lcs(n=3000):
    numbers = [x % 4 for x in islice(random_numbers(), 2 * n)]
    x, y = numbers[:n], numbers[n:]
    d = [[0] * (n + 1) for _ in range(n + 1)]
    for i, a in enumerate(x, 1):
        for j, b in enumerate(y, 1):
            d[i][j] = d[i - 1][j - 1] + 1 if a == b else max(d[i - 1][j], d[i][j - 1])
    print(d[n][n])


LIMIT = 600_000
lengths = [0] * LIMIT


def chain(n):
    if n == 1:
        return 1
    if n < LIMIT and lengths[n]:
        return lengths[n]
    length = 1 + chain(3 * n + 1 if n % 2 else n // 2)
    if n < LIMIT:
        lengths[n] = length
    return length


def collatz():
    print(max(chain(i) for i in range(1, LIMIT)))


def sieve(n=10_000_000):
    prime = [True] * n
    prime[0] = prime[1] = False
    for i in range(2, int(n**0.5) + 1):
        if prime[i]:
            for j in range(i * i, n, i):
                prime[j] = False
    print(sum(i for i, p in enumerate(prime) if p))


def pi():
    """Each new random number takes the place of one that waits, which comes out."""
    state = 42

    def step():
        nonlocal state
        state = (state * 6364136223846793005 + 1442695040888963407) % 2**64
        return state

    waiting = [step() for _ in range(1024)]

    def number():
        new = step()
        place = (new >> 32) % 1024
        old, waiting[place] = waiting[place], new
        return old

    inside = 0
    for _ in range(3_000_000):
        x, y = number() >> 34, number() >> 34
        if x * x + y * y < 2**60:
            inside += 1
    print(inside)


def startup():
    print(0)


globals()[sys.argv[1]]()
