class ConstVarNarrow {
    static final int BASE = 10;
    static final int LIMIT = BASE + 5;
    static final short SMALL = 12;

    public static void main(String[] args) {
        final int n = 3;
        byte b = n;
        short s = n + 100;
        char c = n + 64;
        int multiplied = n * LIMIT;
        final int cond = true ? 7 : 99;
        byte condByte = cond;
        int[] values = new int[n];
        byte qualified = ConstVarNarrow.BASE;
        byte fromShortField = SMALL;
        final int negative = -2;
        byte negativeByte = negative;

        System.out.println(b);
        System.out.println(s);
        System.out.println((int) c);
        System.out.println(multiplied);
        System.out.println(condByte);
        System.out.println(values.length);
        System.out.println(qualified);
        System.out.println(fromShortField);
        System.out.println(negativeByte);
    }
}
