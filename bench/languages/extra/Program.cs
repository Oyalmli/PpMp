using System;
using System.Numerics;

Console.WriteLine(args[0] == "fib" ? Fib(40) : LongNumber());

static long Fib(long n) => n < 2 ? n : Fib(n - 1) + Fib(n - 2);

static long LongNumber()
{
    BigInteger x = 0, y = 1;
    for (int i = 0; i < 100_000; i++)
        (x, y) = (y, x + y);
    return x.GetByteCount(isUnsigned: true);
}
