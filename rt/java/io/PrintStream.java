/* java.io.PrintStream —— Bootstrap 里的打印流。

   方法体全部在 csgv 的原生注册表里（ACC_NATIVE）：class 文件只声明「怎么调」，
   「怎么打印」由 VM 实现（JVMS 2.6：native 方法没有 Code 属性）。
   fd 决定输出流：1=stdout（System.out），2=stderr（System.err）。 */

package java.io;

public class PrintStream {
    private int fd;

    public PrintStream(int target) {
        this.fd = target;
    }

    public native void print(String s);
    public native void print(int x);
    public native void print(long x);
    public native void print(float x);
    public native void print(double x);
    public native void print(boolean x);
    public native void print(char x);
    public native void print(Object o);

    public native void println();
    public native void println(String s);
    public native void println(int x);
    public native void println(long x);
    public native void println(float x);
    public native void println(double x);
    public native void println(boolean x);
    public native void println(char x);
    public native void println(Object o);
}