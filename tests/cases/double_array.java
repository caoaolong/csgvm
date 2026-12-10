class DoubleArray {
    public static void main(String[] args) {
        double[] a = new double[3];
        a[0] = 10.0;
        a[1] = 20.0;
        a[2] = a[0] + a[1];
        System.out.println(a[0]);
        System.out.println(a[1]);
        System.out.println(a[2]);
        System.out.println(a.length);
        a[0] = 1.5;
        System.out.println(a[0]);
    }
}
