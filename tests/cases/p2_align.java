public class P2Align {
    interface Fn<T, R> { R apply(T x); }
    static class Box<T> {
        T v;
        Box(T v) { this.v = v; }
        T get() { return v; }
    }
    static <T, R> R map(T x, Fn<T, R> f) { return f.apply(x); }
    static <T> T first(T... xs) { return xs[0]; }
    static <T> int count(T... xs) { return xs.length; }
    public static void main(String[] args) {
        String s = map("abc", x -> x + "!");
        System.out.println(s);
        Integer n = map(Integer.valueOf(4), x -> x.intValue() + 1);
        System.out.println(n.intValue());
        Fn<String, Integer> f = String::length;
        System.out.println(f.apply("hello").intValue());
        String w = first("x", "y");
        System.out.println(w);
        System.out.println(count("a", "b", "c"));
    }
}