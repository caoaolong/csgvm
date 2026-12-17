public class anon_enclosing {
    interface Task { int run(int x); }
    interface Action { void go(); }

    int f = 7;
    int twice(int v) { return v * 2; }

    Task make(int d) {
        final int k = d + 1;
        return new Task() {
            public int run(int x) { return twice(x) + f + k; }
        };
    }

    static int compute(int base) {
        final int k = base + 1;
        Task t = new Task() {
            public int run(int x) { return x * k; }
        };
        Action r = new Action() { public void go() { System.out.println("run:" + k); } };
        r.go();
        return t.run(5);
    }

    public static void main(String[] args) {
        anon_enclosing a = new anon_enclosing();
        System.out.println(compute(2));
        System.out.println(a.make(3).run(5));
        Base b = new Base(9) {
            public int get() { return v * 3; }
        };
        System.out.println(b.get());
    }
}

abstract class Base {
    int v;
    Base(int x) { this.v = x; }
    abstract int get();
}
