class ConstFieldRangeBad {
    static final int N = 300;

    public static void main(String[] args) {
        byte b = N;
        System.out.println(b);
    }
}
