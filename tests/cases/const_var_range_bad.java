class ConstVarRangeBad {
    public static void main(String[] args) {
        final int n = 300;
        byte b = n;
        System.out.println(b);
    }
}
