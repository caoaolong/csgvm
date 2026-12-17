class P3LocalCapture {
    int compute(int x) {
        int y = 5;
        class Local {
            int v = x + y;
            Local(int z) { v = v + z; }
            Local() { }
            int sum(int k) { return v + k + x + y; }
        }
        Local a = new Local(7);
        Local b = new Local();
        return a.sum(1) + b.sum(2);
    }

    int blockScope(int p) {
        int a = 3;
        {
            int p = 11;
            class Inner {
                int get() { return a + p; }
            }
            System.out.println(new Inner().get());
        }
        return a + p;
    }

    void run() {
        class Simple {
            int f() { return 9; }
        }
        System.out.println(new Simple().f());
    }

    public static void main(String[] args) {
        P3LocalCapture o = new P3LocalCapture();
        System.out.println(o.compute(6));
        System.out.println(o.blockScope(4));
        o.run();
    }
}