class ArrayNarrowBad {
    public static void main(String[] args) {
        long wide = 1L;
        byte narrow = wide;
        System.out.println(narrow);
    }
}
