public class Inherit extends Base {
    public static void main(String[] args) {
        Sub s = new Sub();
        s.a = 3;
        s.c = 4;
        System.out.println(s.sum());
        System.out.println(s.twice());
        s.bump();
        System.out.println(s.a);
        System.out.println(zero());
        System.out.println(s.tag());
        Sub t = new Sub();
        t.a = 10;
        t.c = 20;
        System.out.println(t.sum());
        System.out.println(s.sum());
    }
}

class Base {
    int a;
    static int zero() { return 7; }
    int twice() { return a + a; }
    void bump() { a = a + 1; }
    String tag() { return "base:" + a; }
}

class Sub extends Base {
    int c;
    int sum() { return a + c; }
}
