interface IntOp {
    int apply(int x);
}

interface PlusOp {
    int apply(Counter c, int x);
}

interface Maker {
    Counter make(int b);
}

class Counter {
    int base;

    Counter(int b) {
        base = b;
    }

    int plus(int x) {
        return base + x;
    }

    static int twice(int x) {
        return x * 2;
    }
}

public class LambdaMethodRef {
    int via(int x) {
        return x + 1;
    }

    private int secret(int x) {
        return x * 10;
    }

    public static void main(String[] args) {
        IntOp stat = Counter::twice;
        System.out.println(stat.apply(9));

        Counter c = new Counter(100);
        IntOp bound = c::plus;
        System.out.println(bound.apply(5));

        PlusOp unbound = Counter::plus;
        System.out.println(unbound.apply(c, 5));

        Maker mk = Counter::new;
        Counter made = mk.make(7);
        System.out.println(made.base);

        LambdaMethodRef obj = new LambdaMethodRef();
        IntOp via = obj::via;
        System.out.println(via.apply(4));

        IntOp priv = obj::secret;
        System.out.println(priv.apply(4));
    }
}
