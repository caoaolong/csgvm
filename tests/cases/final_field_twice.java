class FinalFieldTwice {
    final int v;

    FinalFieldTwice() {
        this.v = 1;
        this.v = 2;
    }

    public static void main(String[] args) {
        System.out.println(new FinalFieldTwice().v);
    }
}