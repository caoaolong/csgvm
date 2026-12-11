/* 按 Code.max_locals / max_stack 建帧：多局部 + 类别 2 运算仍可跑 */
public class FrameCaps {
    public static void main(String[] args) {
        int a0 = 1;
        int a1 = 2;
        int a2 = 3;
        int a3 = 4;
        int a4 = 5;
        int a5 = 6;
        int a6 = 7;
        int a7 = 8;
        long L = 10L;
        double D = 1.5;
        int s = a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7;
        System.out.println(s);
        System.out.println(L + 1L);
        System.out.println(D + D);
    }
}
