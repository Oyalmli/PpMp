using System;
using System.Collections.Generic;
using System.Linq;

long seed = 42;
int Next() { seed = (seed * 1103515245 + 12345) % 2147483648; return (int)(seed / 1000); }

switch (args[0])
{
    case "words": Words(); break;
    case "sort": Sort(); break;
    case "queens": Console.WriteLine(new Board(12).Place(0)); break;
    case "floyd": Floyd(); break;
    case "life": Life(); break;
    case "lcs": Lcs(); break;
    case "collatz": Collatz(); break;
    case "sieve": Sieve(); break;
    default: Console.WriteLine(0); break;
}

void Words()
{
    var counts = new Dictionary<string, int>();
    while (Console.ReadLine() is { } line)
        foreach (var word in line.Split(' '))
            counts[word] = counts.GetValueOrDefault(word) + 1;
    Console.WriteLine(counts.Count);
    Console.WriteLine(counts.Values.Max());
}

void Sort()
{
    var a = new int[3_000_000];
    for (int i = 0; i < a.Length; i++) a[i] = Next();
    Array.Sort(a);
    long sum = 0;
    for (int i = 0; i < a.Length; i++) sum += (long)a[i] * (i % 7);
    Console.WriteLine(sum);
}

void Floyd()
{
    const int n = 400;
    var d = new int[n, n];
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) d[i, j] = (int)((i * n + j) * 7919L % 1009) + 1;
    for (int k = 0; k < n; k++)
        for (int i = 0; i < n; i++)
            for (int j = 0; j < n; j++) d[i, j] = Math.Min(d[i, j], d[i, k] + d[k, j]);
    Console.WriteLine(d.Cast<int>().Sum());
}

void Life()
{
    const int n = 16384;
    int[] offsets = [1, 127, 128, 129, n - 1, n - 127, n - 128, n - 129];
    var a = new bool[n];
    for (int i = 0; i < n; i++) a[i] = Next() % 3 == 0;
    for (int k = 0; k < 400; k++)
    {
        var b = new bool[n];
        for (int i = 0; i < n; i++)
        {
            int near = 0;
            foreach (int d in offsets) if (a[(i + d) % n]) near++;
            b[i] = near == 3 || near == 2 && a[i];
        }
        a = b;
    }
    Console.WriteLine(a.Count(x => x));
}

void Lcs()
{
    const int n = 3000;
    var x = new int[n];
    var y = new int[n];
    for (int i = 0; i < n; i++) x[i] = Next() % 4;
    for (int i = 0; i < n; i++) y[i] = Next() % 4;
    var d = new int[n + 1, n + 1];
    for (int i = 1; i <= n; i++)
        for (int j = 1; j <= n; j++)
            d[i, j] = x[i - 1] == y[j - 1] ? d[i - 1, j - 1] + 1 : Math.Max(d[i - 1, j], d[i, j - 1]);
    Console.WriteLine(d[n, n]);
}

void Collatz()
{
    var known = new Dictionary<long, int>();
    int Chain(long n)
    {
        if (n == 1) return 1;
        if (known.TryGetValue(n, out int len)) return len;
        return known[n] = 1 + Chain(n % 2 == 0 ? n / 2 : 3 * n + 1);
    }
    Console.WriteLine(Enumerable.Range(1, 599_999).Max(i => Chain(i)));
}

void Sieve()
{
    const int n = 10_000_000;
    var composite = new bool[n];
    long sum = 0;
    for (int i = 2; i < n; i++)
    {
        if (composite[i]) continue;
        sum += i;
        for (long j = (long)i * i; j < n; j += i) composite[j] = true;
    }
    Console.WriteLine(sum);
}

class Board(int n)
{
    readonly bool[] cols = new bool[n], up = new bool[2 * n], down = new bool[2 * n];
    public long Place(int r)
    {
        if (r == n) return 1;
        long count = 0;
        for (int c = 0; c < n; c++)
        {
            if (cols[c] || up[r + c] || down[r - c + n]) continue;
            cols[c] = up[r + c] = down[r - c + n] = true;
            count += Place(r + 1);
            cols[c] = up[r + c] = down[r - c + n] = false;
        }
        return count;
    }
}
