class IncDec {
    static int staticValue;
    int fieldValue;

    static int twice(int x) {
        return x * 2;
    }

    public static void main(String[] args) {
        int i = 10;
        int postInt = i++;
        int preInt = ++i;
        System.out.println(postInt);
        System.out.println(preInt);
        System.out.println(i);

        int d = 5;
        System.out.println(d--);
        System.out.println(--d);

        byte b = 127;
        b++;
        System.out.println(b);

        short s = 32767;
        s++;
        System.out.println(s);

        char c = 65535;
        c++;
        System.out.println((int) c);

        long l = 1L;
        System.out.println(l++);
        System.out.println(++l);

        double dv = 1.5;
        System.out.println(dv++);
        System.out.println(++dv);

        staticValue = 7;
        System.out.println(staticValue++);
        System.out.println(++staticValue);

        IncDec obj = new IncDec();
        obj.fieldValue = 20;
        System.out.println(obj.fieldValue--);
        System.out.println(--obj.fieldValue);

        int[] ia = new int[3];
        ia[0] = 1;
        ia[1] = 2;
        System.out.println(ia[1]++);
        System.out.println(ia[1]);
        System.out.println(++ia[0]);

        long[] la = new long[2];
        la[0] = 30L;
        la[1] = 40L;
        System.out.println(la[0]--);
        System.out.println(--la[1]);

        byte[] ba = new byte[1];
        ba[0] = 127;
        ba[0]++;
        System.out.println(ba[0]);

        char[] ca = new char[1];
        ca[0] = 65535;
        ca[0]++;
        System.out.println((int) ca[0]);

        int sum = 0;
        for (int k = 0; k < 3; k++) {
            sum += k;
        }
        System.out.println(sum);

        int q = 4;
        System.out.println(twice(q++));
        System.out.println(q);

        obj.fieldValue = 5;
        obj.fieldValue++;
        System.out.println(obj.fieldValue);
    }
}
