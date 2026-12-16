public class ExtHelper {
    public int twice(int x) { return x * 2; }

    public int add(int a, int b) { return a + b; }

    public String tag(String s) { return "[" + s + "]"; }

    public long widen(long x) { return x + 1; }

    public int overload(int x) { return x + 100; }

    public int overload(String s) { return s.length(); }
}