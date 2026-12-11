class LongArray2 {
    public static void main(String[] args) {
        long[][] a = new long[2][3];
        a[0][0] = 1L;
        a[0][1] = 2L;
        a[1][2] = 9L;
        System.out.println(a.length);
        System.out.println(a[0].length);
        System.out.println(a[0][1]);
        System.out.println(a[1][2]);
    }
}
