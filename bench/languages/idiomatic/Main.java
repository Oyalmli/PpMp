import java.io.*;
import java.util.*;
import java.util.stream.*;

public class Main {
    static long seed = 42;
    static int next() { seed = (seed * 1103515245L + 12345) % 2147483648L; return (int) (seed / 1000); }

    static void words() throws IOException {
        Map<String, Integer> counts = new HashMap<>();
        try (var in = new BufferedReader(new InputStreamReader(System.in))) {
            String line;
            while ((line = in.readLine()) != null)
                for (String word : line.split(" ")) counts.merge(word, 1, Integer::sum);
        }
        System.out.println(counts.size());
        System.out.println(Collections.max(counts.values()));
    }

    static void sort() {
        int[] a = new int[3_000_000];
        for (int i = 0; i < a.length; i++) a[i] = next();
        Arrays.sort(a);
        long sum = 0;
        for (int i = 0; i < a.length; i++) sum += (long) a[i] * (i % 7);
        System.out.println(sum);
    }

    static final int N = 12;
    static boolean[] cols = new boolean[N], up = new boolean[2 * N], down = new boolean[2 * N];
    static long place(int r) {
        if (r == N) return 1;
        long n = 0;
        for (int c = 0; c < N; c++) {
            if (cols[c] || up[r + c] || down[r - c + N]) continue;
            cols[c] = up[r + c] = down[r - c + N] = true;
            n += place(r + 1);
            cols[c] = up[r + c] = down[r - c + N] = false;
        }
        return n;
    }

    static void floyd() {
        int n = 400;
        int[][] d = new int[n][n];
        for (int i = 0; i < n; i++)
            for (int j = 0; j < n; j++) d[i][j] = (int) ((i * n + j) * 7919L % 1009) + 1;
        for (int k = 0; k < n; k++)
            for (int i = 0; i < n; i++) {
                int first = d[i][k];
                for (int j = 0; j < n; j++) d[i][j] = Math.min(d[i][j], first + d[k][j]);
            }
        System.out.println(Arrays.stream(d).flatMapToInt(Arrays::stream).asLongStream().sum());
    }

    static void life() {
        int n = 16384;
        int[] a = new int[n];
        for (int i = 0; i < n; i++) a[i] = next() % 3 == 0 ? 1 : 0;
        for (int k = 0; k < 400; k++) {
            int[] b = new int[n];
            for (int i = 0; i < n; i++) {
                int up = i + n - 128, down = i + 128;
                int near = a[(up - 1) % n] + a[up % n] + a[(up + 1) % n] + a[(i + n - 1) % n]
                         + a[(i + 1) % n] + a[(down - 1) % n] + a[down % n] + a[(down + 1) % n];
                b[i] = near == 3 || near == 2 && a[i] == 1 ? 1 : 0;
            }
            a = b;
        }
        System.out.println(Arrays.stream(a).sum());
    }

    static void lcs() {
        int n = 3000;
        int[] x = new int[n], y = new int[n];
        for (int i = 0; i < n; i++) x[i] = next() % 4;
        for (int i = 0; i < n; i++) y[i] = next() % 4;
        int[][] d = new int[n + 1][n + 1];
        for (int i = 1; i <= n; i++)
            for (int j = 1; j <= n; j++)
                d[i][j] = x[i - 1] == y[j - 1] ? d[i - 1][j - 1] + 1 : Math.max(d[i - 1][j], d[i][j - 1]);
        System.out.println(d[n][n]);
    }

    static final int LIMIT = 600_000;
    static int[] lengths = new int[LIMIT];
    static int chain(long n) {
        if (n == 1) return 1;
        if (n < LIMIT && lengths[(int) n] != 0) return lengths[(int) n];
        int len = 1 + chain(n % 2 == 0 ? n / 2 : 3 * n + 1);
        if (n < LIMIT) lengths[(int) n] = len;
        return len;
    }

    static void sieve() {
        int n = 10_000_000;
        boolean[] composite = new boolean[n];
        long sum = 0;
        for (int i = 2; i < n; i++) {
            if (composite[i]) continue;
            sum += i;
            for (long j = (long) i * i; j < n; j += i) composite[(int) j] = true;
        }
        System.out.println(sum);
    }

    // Random numbers of 64 bits. Each new one takes the place of one that waits, which comes out.
    static long state = 42;
    static long[] waiting = new long[1024];
    static long step() { return state = state * 6364136223846793005L + 1442695040888963407L; }
    static long number() {
        long made = step();
        int place = (int) (made >>> 32) & 1023;
        long old = waiting[place];
        waiting[place] = made;
        return old;
    }
    static void pi() {
        Arrays.setAll(waiting, i -> step());
        int inside = 0;
        for (int i = 0; i < 3_000_000; i++) {
            long x = number() >>> 34, y = number() >>> 34;
            if (x * x + y * y < 1L << 60) inside++;
        }
        System.out.println(inside);
    }

    public static void main(String[] args) throws IOException {
        switch (args[0]) {
            case "words" -> words();
            case "sort" -> sort();
            case "queens" -> System.out.println(place(0));
            case "floyd" -> floyd();
            case "life" -> life();
            case "lcs" -> lcs();
            case "collatz" -> System.out.println(LongStream.range(1, LIMIT).mapToInt(Main::chain).max().getAsInt());
            case "sieve" -> sieve();
            case "pi" -> pi();
            default -> System.out.println(0);
        }
    }
}
