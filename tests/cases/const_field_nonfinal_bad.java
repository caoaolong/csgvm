class ConstFieldNonFinalBad {
    static int n = 3;

    public static void main(String[] args) {
        byte b = n;
        System.out.println(b);
    }
}
