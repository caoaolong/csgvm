class DoubleArray2 {
    public static void main(String[] args) {
        double[][] a = new double[2][3];
        a[0][0] = 1.0;
        a[0][1] = 2.5;
        a[1][2] = 9.0;
        System.out.println(a.length);
        System.out.println(a[0].length);
        System.out.println(a[0][1]);
        System.out.println(a[1][2]);
    }
}
