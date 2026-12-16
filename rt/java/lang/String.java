/* java.lang.String —— Bootstrap 中的最小字符串类。

   第一阶段采用 JDK 8 风格的 char[] value 内部表示；方法体由 csgv 原生注册表
   实现（ACC_NATIVE，无 Code）。VM 另保存一份 UTF-8 文本缓存，仅供打印、
   拼接 recipe 等运行时路径使用，不是 Java 可见字段。 */

package java.lang;

public final class String {
    private final char[] value;

    public native int length();
    public native boolean equals(Object other);
    public native int hashCode();
    public native char charAt(int index);
    public native String substring(int beginIndex);
    public native String substring(int beginIndex, int endIndex);
    public native int indexOf(int ch);
    public native int indexOf(int ch, int fromIndex);
    public native String concat(String str);
}
