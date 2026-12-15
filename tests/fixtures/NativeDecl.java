/* S2 native 契约的编译期夹具：native 方法只进方法表（ACC_NATIVE），不生成 Code 属性。
   仅由 tests/smoke.ps1 用 csgc 编译后检查产物，不在两轨里运行。 */
public class NativeDecl {
    public static native int add(int a, int b);

    public native void ping();

    public static void main(String[] args) {
        System.out.println(add(1, 2));
    }
}