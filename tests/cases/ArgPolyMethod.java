class ArgPolyMethod {
    static int take(ArgPolyValue value) {
        return value.value();
    }

    static int take(String unused) {
        return -1;
    }

    static long numeric(long value) {
        return value;
    }

    static long numeric(String unused) {
        return -1L;
    }

    static int sum(ArgPolyValue... values) {
        int total = 0;
        for (int i = 0; i < values.length; i++) {
            total += values[i].value();
        }
        return total;
    }

    public static void main(String[] args) {
        ArgPolyA a = new ArgPolyA();
        ArgPolyB b = new ArgPolyB();

        boolean first = args.length == 0;
        boolean second = args.length != 0;

        System.out.println(take(first ? a : b));
        System.out.println(take(second ? a : b));
        System.out.println(numeric(first ? 1 : 2L));
        System.out.println(sum(first ? a : b, second ? a : b));
        System.out.println(take(first ? (second ? a : b) : b));
        System.out.println(take(second ? a : (first ? a : b)));
        System.out.println(sum(first ? (second ? a : b) : b,
                               second ? b : a));
    }
}
