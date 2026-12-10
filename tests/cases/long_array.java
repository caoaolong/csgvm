class LongArray {
    public static void main(String[] args) {
        long[] a = new long[3];
        a[0] = 10L;
        a[1] = 20L;
        a[2] = a[0] + a[1];
        System.out.println(a[0]);
        System.out.println(a[1]);
        System.out.println(a[2]);
        System.out.println(a.length);
        System.out.println(10000000000L);
        a[0] = 10000000000L;
        System.out.println(a[0]);
    }
}
