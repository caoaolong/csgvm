public class AbstractNew {
    public static void main(String[] args) {
        NUnit u = new NUnit();
        System.out.println(u.apply(1));
    }
}

abstract class NUnit {
    abstract int apply(int x);
}
