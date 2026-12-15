class CompoundAssign {
    static int staticValue = 10;
    int fieldValue = 3;

    public static void main(String[] args) {
        byte b = 1;
        b += 2;

        short s = 3;
        s *= 2;

        char c = 'A';
        c += 1;

        int x = 10;
        x -= 3;
        x <<= 1;

        long wide = 100L;
        wide += 200L;

        float f = 1.5f;
        f *= 2;

        double d = 2.5;
        d += 0.25;

        int[] ia = new int[1];
        ia[0] = 5;
        ia[0] += 200;

        byte[] ba = new byte[1];
        ba[0] = 100;
        ba[0] += 200;

        CompoundAssign obj = new CompoundAssign();
        obj.fieldValue += 10;
        staticValue += 5;

        System.out.println(b);
        System.out.println(s);
        System.out.println(c + 0);
        System.out.println(x);
        System.out.println(wide);
        System.out.println(f);
        System.out.println(d);
        System.out.println(ia[0]);
        System.out.println(ba[0]);
        System.out.println(obj.fieldValue);
        System.out.println(staticValue);
    }
}
