interface TwoOps {
    int a();
    int b();
}

class LambdaNotFunctional {
    public static void main(String[] args) {
        TwoOps t = () -> 1;
    }
}
