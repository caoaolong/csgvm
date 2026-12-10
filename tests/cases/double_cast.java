class DoubleCast {
    public static void main(String[] args) {
        int i = 42;
        double d = (double)i;
        System.out.println(d);
        long L = 100L;
        double g = (double)L;
        System.out.println(g);
        float f = 3.9f;
        System.out.println((double)f);
        double x = 3.9;
        System.out.println((int)x);
        System.out.println((long)x);
        System.out.println((float)x);
        System.out.println((double)7);
    }
}
