class Array2_3d {
    public static void main(String[] args) {
        int[][][] a = new int[2][3][4];
        a[0][0][0] = 1;
        a[0][1][2] = 5;
        a[1][2][3] = 9;
        System.out.println(a.length);
        System.out.println(a[0].length);
        System.out.println(a[0][0].length);
        System.out.println(a[0][1][2]);
        System.out.println(a[1][2][3]);
    }
}
