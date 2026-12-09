public class AbstractTemplate {
    public static void main(String[] args) {
        TUnit u = new TAdder(5);
        TUnit v = new TDoubler();
        System.out.println(u.run(4));
        System.out.println(v.run(4));
        System.out.println(u.tag());
        System.out.println(v.tag());
    }
}

abstract class TUnit {
    int base;
    TUnit(int base) { this.base = base; }
    abstract int apply(int x);
    int run(int x) { return apply(x) + base; }
    String tag() { return "unit-" + apply(base); }
}

class TAdder extends TUnit {
    TAdder(int base) { super(base); }
    int apply(int x) { return x + 1; }
}

class TDoubler extends TUnit {
    TDoubler() { super(0); }
    int apply(int x) { return x * 2; }
}
