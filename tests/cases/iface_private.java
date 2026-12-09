public class PrivDemo {
    public static void main(String[] args) {
        ZImpl z = new ZImpl();
        System.out.println(z.describe());
        System.out.println(ZShape.tag());
    }
}

interface ZShape {
    String name();
    default String describe() { return tag() + ":" + wrap(name()); }
    private String wrap(String s) { return "[" + s + "]"; }
    static String tag() { return "shape"; }
}

class ZImpl implements ZShape {
    public String name() { return "impl"; }
}
