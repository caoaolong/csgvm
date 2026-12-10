class Array2String {
    public static void main(String[] args) {
        String[][] a = new String[2][1];
        a[0][0] = "hi";
        a[1][0] = "ok";
        System.out.println(a[0][0]);
        System.out.println(a[1][0]);
        System.out.println(a.length);
    }
}
