/* 虚调用去虚拟化 + 一般方法内联的语义对照夹具。
   覆盖：单态虚方法内联（读写本类 int 实例字段）、只读字段、多态调用点（子类覆盖）、
   null 接收者（必须仍抛 NPE）、数组里不同实现混合（双态）等。 */
public class VCallT {
    static class Node {
        int v;
        int w;

        Node(int v, int w) { this.v = v; this.w = w; }

        int bump(int d) { int t = v + d; v = t ^ (t << 1); return t; }

        int mix(int x) { int t = v ^ x; v = t + (t >>> 3); w = w + (t & 7); return t; }

        int readOnly(int x) { return v + x; }
    }

    static class Sub extends Node {
        Sub(int v, int w) { super(v, w); }

        int bump(int d) { int t = v - d; v = t + 5; return t * 2; }
    }

    public static void main(String[] args) {
        int n = 20000;
        Node p = new Node(3, 4);
        long s = 0;
        for (int i = 0; i < n; i++) s += p.bump(i);
        System.out.println("t1=" + s + " v=" + p.v);

        Node q = new Sub(7, 1);
        long s2 = 0;
        for (int i = 0; i < n; i++) s2 += q.bump(i);
        System.out.println("t2=" + s2 + " v=" + q.v);

        long s3 = 0;
        for (int i = 0; i < n; i++) { s3 += p.mix(i); s3 += p.readOnly(i); }
        System.out.println("t3=" + s3 + " v=" + p.v + " w=" + p.w);

        Node r = null;
        int caught = 0;
        try { r.bump(1); } catch (NullPointerException e) { caught = 1; }
        System.out.println("t4=" + caught);

        Node[] arr = new Node[] { new Node(1, 2), new Sub(3, 4) };
        long s4 = 0;
        for (int i = 0; i < n; i++) s4 += arr[i & 1].bump(i);
        System.out.println("t5=" + s4);
    }
}
