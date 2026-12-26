public class RetT {
    static int f(int x) { return x * 3 + 1; }
    static long g(int x) { return (long) x * 5; }
    static void v(int x) { }

    public static void main(String[] args) {
        int a = f(2);
        System.out.println("t1=" + a);
        long s = 0;
        s += f(3);
        System.out.println("t2=" + s);
        long t = g(4);
        System.out.println("t3=" + t);
        v(5);
        int k = 0;
        for (int i = 0; i < 200000; i++) k = f(k & 1023);
        System.out.println("t4=" + k);
        long u = 0;
        for (int i = 0; i < 200000; i++) u += f(i & 1023);
        System.out.println("t5=" + u);
    }
}
