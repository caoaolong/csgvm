class TernaryNarrowBad {
    public static void main(String[] args) {
        boolean flag = true;
        int x = 1;
        byte b = flag ? x : 2;
        System.out.println(b);
    }
}
