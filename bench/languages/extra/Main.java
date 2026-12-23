import java.math.BigInteger;

public class Main {
    static long fib(long n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

    static int longNumber() {
        BigInteger x = BigInteger.ZERO, y = BigInteger.ONE;
        for (int i = 0; i < 100_000; i++) {
            BigInteger z = x.add(y);
            x = y;
            y = z;
        }
        return (x.bitLength() + 7) / 8;
    }

    public static void main(String[] args) {
        System.out.println(args[0].equals("fib") ? fib(40) : longNumber());
    }
}
