class Array2Byte {
    public static void main(String[] args) {
        byte[][] a = new byte[1][2];
        a[0][0] = (byte) 200;
        a[0][1] = -1;
        System.out.println(a[0][0]);
        System.out.println(a[0][1]);
    }
}
