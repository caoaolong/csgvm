class TernaryNumeric {
    static long asLong(boolean c, int x, long y) {
        return c ? x : y;
    }

    static double asDouble(boolean c, float x, double y) {
        return c ? x : y;
    }

    public static void main(String[] args) {
        boolean t = true;
        boolean f = false;
        int x = 10;
        long y = 20L;
        byte b = 7;
        short s = 8;
        char c = 'A';

        System.out.println(t ? x : y);
        System.out.println(f ? x : y);
        System.out.println(t ? 1.5f : 2.5);
        System.out.println(f ? 1.5f : 2.5);
        System.out.println(t ? b : s);
        System.out.println(f ? b : s);
        System.out.println(t ? c : (char) 66);
        System.out.println(f ? c : (char) 66);
        System.out.println(asLong(false, 3, 40L));
        System.out.println(asDouble(true, 1.5f, 2.5));

        int nested = f ? 1 : (t ? 3 : 4);
        System.out.println(nested);

        long widened = t ? 1 : 2L;
        System.out.println(widened);

        byte constantByte = true ? 1 : 2;
        System.out.println(constantByte);

        char constantChar = false ? 'A' : 67;
        System.out.println(constantChar);
    }
}
