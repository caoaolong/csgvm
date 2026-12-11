class Array2Jagged {
    public static void main(String[] args) {
        int[][] a = new int[2][];
        System.out.println(a.length);
        a[0] = new int[3];
        a[1] = new int[1];
        a[0][1] = 7;
        a[1][0] = 9;
        System.out.println(a[0].length);
        System.out.println(a[1].length);
        System.out.println(a[0][1]);
        System.out.println(a[1][0]);
    }
}
