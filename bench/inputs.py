"""The inputs of the benchmarks that read one. They are the same every time."""
import random
import string


def names():
    rng = random.Random(1)
    vocabulary = ["".join(rng.choices(string.ascii_lowercase, k=rng.randint(3, 8))) for _ in range(5000)]
    return "".join(w + "\n" for w in rng.choices(vocabulary, k=200000)).encode()


def words():
    rng = random.Random(2)
    vocabulary = ["".join(rng.choices(string.ascii_lowercase, k=rng.randint(1, 10))) for _ in range(3000)]
    return "".join(" ".join(rng.choices(vocabulary, k=rng.randint(1, 20))) + "\n" for _ in range(30000)).encode()


def reverse():
    rng = random.Random(3)
    return "".join("".join(rng.choices(string.ascii_letters, k=rng.randint(5, 80))) + "\n" for _ in range(20000)).encode()


def numbers():
    rng = random.Random(4)
    return "".join(f"{rng.randint(-10**rng.randint(1, 15), 10**15)}\n" for _ in range(300000)).encode()


INPUTS = {"names": names, "words": words, "reverse": reverse, "numbers": numbers}
