class FinalFieldAssign {
    final int v = 2;

    public static void main(String[] args) {
        FinalFieldAssign o = new FinalFieldAssign();
        o.v = 3;
        System.out.println(o.v);
    }
}