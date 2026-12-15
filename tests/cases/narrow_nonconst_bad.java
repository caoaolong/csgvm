class NarrowNonConstBad {
    public static void main(String[] args) {
        int x = 200;
        byte b = x;
        System.out.println(b);
    }
}
