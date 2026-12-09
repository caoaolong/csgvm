public class IfaceMulti {
    public static void main(String[] args) {
        MAB ab = new MBoth();
        System.out.println(ab.a());
        System.out.println(ab.b());
        System.out.println(ab.sum());
        System.out.println(MCalc.twice(21));
        MA only = new MBoth();
        System.out.println(only.a());
    }
}

interface MA { int a(); }

interface MB { int b(); }

interface MAB extends MA, MB {
    default int sum() { return a() + b(); }
}

class MBoth implements MAB {
    public int a() { return 1; }
    public int b() { return 2; }
}

interface MCalc {
    static int twice(int x) { return x * 2; }
}
