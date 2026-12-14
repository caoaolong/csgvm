interface IntOp {
    int apply(int x);
}

class LambdaNoTarget {
    public static void main(String[] args) {
        System.out.println(x -> x + 1);
    }
}
