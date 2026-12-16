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

        System.out.println(take(true ? a : b));
        System.out.println(take(false ? a : b));
        System.out.println(numeric(true ? 1 : 2L));
        System.out.println(sum(true ? a : b, false ? a : b));
    }
}
