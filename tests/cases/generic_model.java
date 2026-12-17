public class GenericModel {
    static class Box<T> {
        T value;
        Box(T value) { this.value = value; }
        T get() { return value; }
        void set(T value) { this.value = value; }
    }
    interface Holder<T> {
        T get();
        void set(T v);
    }
    static class StrHolder implements Holder<String> {
        String v;
        public String get() { return v; }
        public void set(String v) { this.v = v; }
    }
    static class Base<T> {
        T v;
        T get() { return v; }
        void set(T v) { this.v = v; }
    }
    static class StrBase extends Base<String> {
        String get() { return v; }
        void set(String v) { this.v = v; }
    }
    static <T> T id(T x) { return x; }
    static <T> T pick(T a, T b) { return a; }
    public static void main(String[] args) {
        Box<String> b = new Box<String>("hi");
        b.set("yo");
        String s = b.get();
        System.out.println(s);
        System.out.println(s.length());
        String t = id("abc");
        System.out.println(t.length());
        Holder<String> h = new StrHolder();
        h.set("hx");
        System.out.println(h.get());
        Base<String> base = new StrBase();
        base.set("bx");
        System.out.println(base.get());
        System.out.println(id("ok"));
    }
}