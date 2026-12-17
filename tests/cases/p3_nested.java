class P3Nested {
    private int outerBase = 5;

    int call() {
        Inner in = new Inner(10);
        return in.add(3, 4) + outerBase;
    }

    class Inner {
        int base;
        Inner(int b) { base = b; }
        int add(int a, int b) { return a + b + base; }
    }

    static class Nested {
        int mul(int a, int b) { return a * b; }
        static int twice(int x) { return x * 2; }
    }

    void run() {
        class Local {
            int mul(int a, int b) { return a * b; }
        }
        Local l = new Local();
        System.out.println(l.mul(6, 7));
    }

    public static void main(String[] args) {
        P3Nested o = new P3Nested();
        System.out.println(o.call());
        Nested n = new Nested();
        System.out.println(n.mul(5, 6));
        System.out.println(Nested.twice(8));
        o.run();
    }
}