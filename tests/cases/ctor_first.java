public class CtorFirst {
    public static void main(String[] args) {
        Child c = new Child();
        System.out.println(c.x);
    }
}

class Base {
    int x;
    Base() { x = 1; }
}

class Child extends Base {
    Child() {
        System.out.println("before");
        super();
    }
}
