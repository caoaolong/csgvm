/* java.lang.System —— 标准输出/错误流。

   out / err 是**真正的静态字段**（描述符 Ljava/io/PrintStream; 与 JDK 逐字一致，
   否则 javac 产物里的 getstatic 会解析不到）；<clinit> 里各建一个 PrintStream：
   fd=1 走 stdout、fd=2 走 stderr。csgv 里不再有 System.out 的特判。 */

package java.lang;

public final class System {
    public static final java.io.PrintStream out = new java.io.PrintStream(1);
    public static final java.io.PrintStream err = new java.io.PrintStream(2);
}