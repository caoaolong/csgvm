class Array2Int {
    public static void main(String[] args) {
        int[][] a = new int[2][3];
        a[0][0] = 1;
        a[0][1] = 2;
        a[1][2] = 9;
        System.out.println(a.length);
        System.out.println(a[0].length);
        System.out.println(a[0][1]);
        System.out.println(a[1][2]);
    }
}
