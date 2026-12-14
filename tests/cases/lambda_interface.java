interface IntOp {
    int apply(int x);
}

interface Util {
    static int twice(int x) {
        return x * 2;
    }

    default IntOp make(int base) {
        return x -> x + base;
    }
}

class Impl implements Util {
}

public class LambdaInterface {
    public static void main(String[] args) {
        IntOp f = Util::twice;
        System.out.println(f.apply(6));

        Impl i = new Impl();
        IntOp g = i.make(10);
        System.out.println(g.apply(5));
    }
}
