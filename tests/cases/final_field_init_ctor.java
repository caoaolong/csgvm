class FinalFieldInitCtor {
    final int v = 2;

    FinalFieldInitCtor() {
        this.v = 3;
    }

    public static void main(String[] args) {
        System.out.println(new FinalFieldInitCtor().v);
    }
}