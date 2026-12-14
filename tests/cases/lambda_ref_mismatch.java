interface IntOp {
    int apply(int x);
}

class Counter {
    int base;

    int plus(int x) {
        return base + x;
    }
}

class LambdaRefMismatch {
    public static void main(String[] args) {
        IntOp f = Counter::plus;
    }
}
