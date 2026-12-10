class LongCast {
    public static void main(String[] args) {
        int i = 42;
        long L = (long)i;
        System.out.println(L);
        long big = 4294967296L;
        int j = (int)big;
        System.out.println(j);
        System.out.println((long)7);
    }
}
