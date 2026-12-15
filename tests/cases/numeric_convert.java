class NumericConvert {
    static long wideField = 7;
    static double doubleField = wideField;

    static long asLong(int x) {
        return x;
    }

    static double asDouble(long x) {
        return x;
    }

    public static void main(String[] args) {
        byte b = 100;
        short s = 20000;
        char c = 'A';

        int sum = b + s + c;
        long wide = sum;
        float f = wide;
        double d = f;
        System.out.println(wide);
        System.out.println(f);
        System.out.println(d);
        System.out.println(asLong(b));
        System.out.println(asDouble(b));
        System.out.println(wideField);
        System.out.println(doubleField);

        System.out.println(1 + 2L);
        System.out.println(1 + 2.5f);
        System.out.println(10L * 2.5);
        System.out.println(1L < 2);

        System.out.println((byte) 200);
        System.out.println((short) 40000);
        System.out.println((char) 65);
        System.out.println((char) 65535 + 0);
        System.out.println((int) 12345678901L);
        System.out.println((int) 3.9);
        System.out.println((byte) -1);

        byte narrowByte = (byte) 200;
        short narrowShort = (short) 40000;
        System.out.println(narrowByte);
        System.out.println(narrowShort);

        System.out.println("b=" + b + ",s=" + s);
        System.out.println("letter=" + c);

        char[] letters = new char[2];
        letters[0] = 'H';
        letters[1] = 'i';
        System.out.print(letters[0]);
        System.out.println(letters[1]);
    }
}
