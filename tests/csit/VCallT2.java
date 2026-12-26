public class VCallT2 {
    static class Node {
        int v;
        Node(int v) { this.v = v; }
        int bump(int d) { int t = v + d; v = t ^ (t << 1); return t; }
    }
    static class Sub extends Node {
        Sub(int v) { super(v); }
        int bump(int d) { int t = v - d; v = t + 5; return t * 2; }
    }
    public static void main(String[] a) {
        Node q = new Sub(7);
        System.out.println("first=" + q.bump(3) + " v=" + q.v);
        long s = 0;
        for (int i = 0; i < 20000; i++) s += q.bump(i);
        System.out.println("t=" + s + " v=" + q.v);
    }
}
