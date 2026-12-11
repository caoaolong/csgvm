class FloatArray2 {
    public static void main(String[] args) {
        float[][] a = new float[2][3];
        a[0][0] = 1.0f;
        a[0][1] = 2.5f;
        a[1][2] = 9.0f;
        System.out.println(a.length);
        System.out.println(a[0].length);
        System.out.println(a[0][1]);
        System.out.println(a[1][2]);
    }
}
