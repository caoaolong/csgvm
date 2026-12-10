class ArrayShort {
    public static void main(String[] args) {
        short[] a = new short[1];
        a[0] = 40000;
        System.out.println(a[0]);
        a[0] = -32769;
        System.out.println(a[0]);
    }
}
