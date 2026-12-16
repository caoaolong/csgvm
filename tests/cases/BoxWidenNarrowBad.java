class BoxWidenNarrowBad {
    public static void main(String[] args) {
        Number number = 1;
        Integer narrowed = number;
        System.out.println(narrowed);
    }
}
