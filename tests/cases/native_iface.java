/* S2 补丁：实现类的 native 方法经接口引用调用（invokeinterface）时，
   必须进入原生方法分派，而不是被当成「未实现的抽象方法」。
   用户自定义 native 没有内建实现，因此预期编译通过、运行到注册表后报
   unsupported native method（见 native_iface.runerr）。 */
class NativeIfaceCall {
    public static void main(String[] args) {
        NativeIface i = new NativeIfaceImpl();
        i.ping();
    }
}

interface NativeIface {
    void ping();
}

class NativeIfaceImpl implements NativeIface {
    public native void ping();
}