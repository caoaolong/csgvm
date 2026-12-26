public class CallBench {
    /* 调用密集型基准：虚调用 + 静态调用混合，被调方都是非平凡方法体，
       用来度量 CSIT 每次 Java 方法调用的固定开销（建帧 / 运行期存根 / 退帧）。 */
    static class Acc {
        int a;

        Acc(int a) { this.a = a; }

        int step(int x) {
            int t = a + x;
            a = t ^ (t << 1);
            return t;
        }

        int fold(int x) {
            int t = a ^ x;
            a = t + (t >>> 3);
            return t;
        }
    }

    static int mix(int a, int b) {
        int r = a * 31 + b;
        r ^= r >>> 7;
        return r + (r & 255);
    }

    public static void main(String[] args) {
        int n = 20000000;
        Acc[] ps = new Acc[8];
        for (int i = 0; i < 8; i++) ps[i] = new Acc(i);
        long sum = 0;
        for (int i = 0; i < n; i++) {
            Acc p = ps[i & 7];
            int v = p.step(i);
            sum += v;
            sum += p.fold(v);
            sum += mix(i, (int) sum);
        }
        System.out.println(sum);
    }
}
