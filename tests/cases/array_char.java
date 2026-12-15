class ArrayChar {
    public static void main(String[] args) {
        char[] a = new char[1];
        a[0] = (char) 65537;
        System.out.println(a[0] + 0);
        a[0] = (char) -1;
        System.out.println(a[0] + 0);
    }
}
