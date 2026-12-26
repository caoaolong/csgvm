public class CallBenchS {
    static int mix(int a, int b) { int r = a * 31 + b; r ^= r >>> 7; return r + (r & 255); }
    public static void main(String[] args) {
        int n = 20000000;
        long sum = 0;
        for (int i = 0; i < n; i++) sum += mix(i, (int) sum);
        System.out.println(sum);
    }
}
