/* 零帧内联语义对照：覆盖 iadd/isub/imul/iand/ior/ixor/ishl/ishr/iushr 与局部变量往返 */
public class InlineT {
    static int f1(int a, int b) { return a * 31 + b; }
    static int f2(int a) { int r = a * 3; r ^= r >>> 7; return r; }
    static int f3(int a, int b) { return (a + b) * (a - b) ^ (a & b) | (a | b); }
    static int f4(int a) { return a << 3; }
    static int f5(int a) { return a >> 2; }
    static int f6(int a) { int t = a >>> 5; return t + (a & 255); }
    static int f7(int a, int b, int c) { return a * b + c; }

    public static void main(String[] args) {
        int s = 0;
        for (int i = -50; i < 50; i++) {
            s += f1(i, i * 3) + f2(i) + f3(i, i + 7) + f4(i) + f5(i) + f6(i) + f7(i, i + 1, i + 2);
        }
        System.out.println(s);
        System.out.println(f1(7, 9) + " " + f2(1234) + " " + f3(11, 3) + " " +
                           f4(-5) + " " + f5(-100) + " " + f6(-100) + " " + f7(2, 3, 4));
    }
}
