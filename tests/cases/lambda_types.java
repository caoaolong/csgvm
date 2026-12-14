interface LongOp {
    long apply(long x);
}

interface StrOp {
    String apply(String s);
}

interface Action {
    void run();
}

public class LambdaTypes {
    public static void main(String[] args) {
        long base = 40L;
        LongOp add = x -> x + base;
        System.out.println(add.apply(2L));

        double d = 1.5;
        LongOp widen = x -> (long)((double)x + d);
        System.out.println(widen.apply(3L));

        StrOp bang = s -> s + "!";
        System.out.println(bang.apply("hi"));

        Action act = () -> {
            System.out.println("ran");
        };
        act.run();
    }
}
