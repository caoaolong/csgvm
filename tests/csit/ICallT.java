/* 接口调用（invokeinterface）语义对照夹具。
   覆盖：单态接口调用直呼与零帧内联（val/bump）、默认方法、多态调用点 PIC 轮转回落、
   long/void 返回、数组参数、接口数组混合实现、null 接收者 NPE。 */
public class ICallT {
    interface I {
        int val();
        int bump(int d);
        default int dbl(int x) { return val() + x; }
    }

    interface J {
        long big(int a, int b);
        void touch(int[] arr);
    }

    static class A implements I {
        int v;
        A(int v) { this.v = v; }
        public int val() { return v; }
        public int bump(int d) { int t = v + d; v = t ^ (t << 1); return t; }
    }

    static class B implements I {
        int v;
        B(int v) { this.v = v; }
        public int val() { return v + 7; }
        public int bump(int d) { int t = v - d; v = t + 3; return t * 2; }
    }

    static class C implements J {
        public long big(int a, int b) { return (long) a * b + 1; }
        public void touch(int[] arr) { arr[0] = arr[0] + 5; }
    }

    static class D implements J {
        public long big(int a, int b) { return (long) a - b; }
        public void touch(int[] arr) { arr[0] = arr[0] - 3; }
    }

    public static void main(String[] args) {
        int n = 20000;
        I i = new A(3);
        long s = 0;
        for (int k = 0; k < n; k++) s += i.val() + i.bump(k);
        System.out.println("t1=" + s + " v=" + ((A) i).v);
        for (int k = 0; k < n; k++) s += i.dbl(k);
        System.out.println("t2=" + s);

        I[] arr = new I[] { new A(1), new B(2) };
        long s2 = 0;
        for (int k = 0; k < n; k++) s2 += arr[k & 1].bump(k);
        System.out.println("t3=" + s2 + " a=" + ((A) arr[0]).v + " b=" + ((B) arr[1]).v);

        J j = new C();
        int[] xs = new int[1];
        long s3 = 0;
        for (int k = 0; k < n; k++) { xs[0] = k; j.touch(xs); s3 += j.big(k, 3); }
        System.out.println("t4=" + s3 + " x=" + xs[0]);

        J[] js = new J[] { new C(), new D() };
        long s4 = 0;
        for (int k = 0; k < n; k++) s4 += js[k & 1].big(k, 5);
        System.out.println("t5=" + s4);

        I nul = null;
        int caught = 0;
        try { nul.val(); } catch (NullPointerException e) { caught = 1; }
        System.out.println("t6=" + caught);
    }
}
