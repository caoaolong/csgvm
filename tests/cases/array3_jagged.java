class Array3Jagged {
    public static void main(String[] args) {
        int[][][] a = new int[2][][];
        System.out.println(a.length);
        a[0] = new int[2][];
        a[0][0] = new int[3];
        a[0][1] = new int[1];
        a[0][0][1] = 7;
        a[0][1][0] = 9;
        System.out.println(a[0].length);
        System.out.println(a[0][0].length);
        System.out.println(a[0][0][1]);
        System.out.println(a[0][1][0]);

        int[][][] b = new int[1][2][];
        b[0][0] = new int[4];
        b[0][0][3] = 8;
        System.out.println(b[0].length);
        System.out.println(b[0][0].length);
        System.out.println(b[0][0][3]);
    }
}
