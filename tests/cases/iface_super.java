public class SuperDemo {
    public static void main(String[] args) {
        WMid m = new WMid();
        System.out.println(m.name());
        WLeaf l = new WLeaf();
        System.out.println(l.name());
        System.out.println(l.callMid());
    }
}

interface WBase {
    default String name() { return "base"; }
}

interface WLayer extends WBase {
    default String name() { return "layer(" + WBase.super.name() + ")"; }
}

class WMid implements WLayer {
    public String name() { return "mid"; }
}

class WLeaf implements WLayer {
    public String name() { return "leaf"; }
    public String callMid() { return WLayer.super.name(); }
}
