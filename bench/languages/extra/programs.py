import sys


def fib(n):
    return n if n < 2 else fib(n - 1) + fib(n - 2)


def long():
    x, y = 0, 1
    for _ in range(100000):
        x, y = y, x + y
    return (x.bit_length() + 7) // 8


print(fib(40) if sys.argv[1] == "fib" else long())
