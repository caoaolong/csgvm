public class InstanceofCast {
    public static void main(String[] args) {
        ICBase b = new ICSub();
        System.out.println(b instanceof ICSub);
        System.out.println(b instanceof ICBase);
        System.out.println(b instanceof ICMark);
        System.out.println(null instanceof ICSub);
        ICSub s = (ICSub) b;
        System.out.println(s.n);
        ICMark m = (ICMark) s;
        System.out.println(m instanceof ICSub);
        ICBase n = null;
        System.out.println(n instanceof ICBase);
        ICBase bad = new ICBase();
        System.out.println(bad instanceof ICSub);
    }
}
class ICBase { int n; }
class ICSub extends ICBase implements ICMark {
    ICSub() { this.n = 7; }
}
interface ICMark {}