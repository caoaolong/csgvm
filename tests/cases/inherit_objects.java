public class InheritObjects {
    static OBase pick(OBase x) { return x; }
    static int read(OBase x) { return x.a; }
    public static void main(String[] args) {
        OSub s = new OSub();
        s.a = 5;
        s.c = 6;
        OBase b = s;
        System.out.println(read(b));
        OBase p = pick(s);
        System.out.println(p.a);
        Box box = new Box();
        box.value = s;
        OBase inner = box.value;
        System.out.println(inner.a + s.c);
    }
}

class OBase {
    int a;
}

class OSub extends OBase {
    int c;
}

class Box {
    OBase value;
}
