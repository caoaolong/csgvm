/* S2：System.out / System.err 是 java/lang/System 的真实静态字段（Ljava/io/PrintStream;），
   打印由 java/io/PrintStream 的 native 方法完成 —— 字节码里只有 getstatic + invokevirtual，
   VM 侧没有任何 println 特判。本用例两轨同源，验证 javac 与 csgc 产物行为一致。 */
public class NativePrint {
    public static void main(String[] args) {
        System.out.println("text");
        System.out.println(42);
        System.out.println(-7L);
        System.out.println(2.5f);
        System.out.println(3.25);
        System.out.println(true);
        System.out.print("a");
        System.out.print("b");
        System.out.println();
        String none = null;
        System.out.println(none);
        System.err.println("to-stderr");
        System.err.print("raw");
        System.err.println();
    }
}