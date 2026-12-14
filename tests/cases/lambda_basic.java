interface IntOp {
    int apply(int x);
}

interface IntSup {
    int get();
}

public class LambdaBasic {
    int field = 10;

    int viaThis(int x) {
        IntOp f = y -> this.field + y;
        return f.apply(x);
    }

    static int run(IntOp op, int v) {
        return op.apply(v);
    }

    static IntOp make(int base) {
        return x -> x + base;
    }

    public static void main(String[] args) {
        int base = 3;
        IntOp square = x -> x * x;
        System.out.println(square.apply(5));
        System.out.println(square instanceof IntOp);

        IntOp capture = x -> x + base;
        System.out.println(capture.apply(4));

        IntSup block = () -> {
            int t = 5;
            return t * 2;
        };
        System.out.println(block.get());

        LambdaBasic obj = new LambdaBasic();
        System.out.println(obj.viaThis(1));

        IntOp nested = x -> {
            IntOp inner = y -> y + x;
            return inner.apply(1);
        };
        System.out.println(nested.apply(10));

        System.out.println(run(x -> x + 1, 41));
        System.out.println(make(10).apply(5));
    }
}
