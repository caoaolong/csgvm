public class CallBenchV {
    static class Acc {
        int a;
        Acc(int a) { this.a = a; }
        int step(int x) { int t = a + x; a = t ^ (t << 1); return t; }
        int fold(int x) { int t = a ^ x; a = t + (t >>> 3); return t; }
    }
    public static void main(String[] args) {
        int n = 20000000;
        Acc[] ps = new Acc[8];
        for (int i = 0; i < 8; i++) ps[i] = new Acc(i);
        long sum = 0;
        for (int i = 0; i < n; i++) {
            Acc p = ps[i & 7];
            sum += p.step(i);
            sum += p.fold(i);
        }
        System.out.println(sum);
    }
}
