public class InheritCycle {
    public static void main(String[] args) {
        System.out.println(1);
    }
}

class A extends B {
    int x;
}

class B extends A {
    int y;
}
