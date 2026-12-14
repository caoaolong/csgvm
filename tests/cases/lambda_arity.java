interface IntOp {
    int apply(int x);
}

class LambdaArity {
    public static void main(String[] args) {
        IntOp f = (x, y) -> x + y;
    }
}
