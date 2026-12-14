interface IntOp {
    int apply(int x);
}

interface Maker {
    Box make(int v);
}

class Box {
    int v;

    Box(int v) {
        this.v = v;
    }

    int plus(int x) {
        return v + x;
    }

    static int twice(int x) {
        return x * 2;
    }
}

public class LambdaSmoke {
    int field = 10;

    int viaThis(int x) {
        IntOp f = y -> this.field + y;
        return f.apply(x);
    }

    public static void main(String[] args) {
        int base = 3;
        IntOp cap = x -> x + base;
        System.out.println(cap.apply(4));

        LambdaSmoke obj = new LambdaSmoke();
        System.out.println(obj.viaThis(1));

        IntOp stat = Box::twice;
        System.out.println(stat.apply(9));

        Box b = new Box(100);
        IntOp bound = b::plus;
        System.out.println(bound.apply(5));

        Maker mk = Box::new;
        Box made = mk.make(7);
        System.out.println(made.v);
    }
}
