public class CtorChain {
    public static void main(String[] args) {
        C c = new C(3);
        System.out.println(c.describe());
        C d = new C("tag");
        System.out.println(d.describe());
        System.out.println(new C().describe());
    }
}

class A {
    int a;
    A() { a = 1; }
}

class B extends A {
    int b = 10;
    B() { this(2); }
    B(int x) { b = b + x; }
    B(String tag) { super(); b = 99; }
}

class C extends B {
    int c;
    C(int v) { super(v + 1); c = v; }
    C(String tag) { super(tag); c = -1; }
    C() { }
    String describe() { return "a=" + a + " b=" + b + " c=" + c; }
}
