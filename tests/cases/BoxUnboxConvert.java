import java.io.Serializable;

class BoxUnboxConvert {
    static int stored;

    static int addOne(int x) {
        return x + 1;
    }

    static long asLong(long x) {
        return x;
    }

    static int returnUnboxed(Integer x) {
        return x;
    }

    static Integer returnBoxed(int x) {
        return x;
    }

    static Long consumeLong(Long x) {
        return x;
    }

    static boolean returnUnboxedBoolean(Boolean x) {
        return x;
    }

    public static void main(String[] args) {
        Integer n = 10;

        int arithmetic = n + 5;
        int argument = addOne(n);
        long widened = asLong(n);
        int returned = returnUnboxed(n);
        Integer boxedReturn = returnBoxed(20);
        Long widenedBoxed = 3;
        Long widenedArgument = consumeLong(4);

        stored = n;
        int[] values = new int[1];
        values[0] = n;

        Number number = n;
        Serializable serializable = n;
        Object object = n;
        boolean sameReference = (number == n);

        int compound = 5;
        compound += n;
        boolean primitiveEquals = (n == 10);
        int negated = -n;
        Boolean flag = true;
        boolean booleanUnboxed = returnUnboxedBoolean(flag);

        System.out.println(arithmetic);
        System.out.println(argument);
        System.out.println(widened);
        System.out.println(returned);
        System.out.println(boxedReturn.intValue());
        System.out.println(widenedBoxed.longValue());
        System.out.println(widenedArgument.longValue());
        System.out.println(stored);
        System.out.println(values[0]);
        System.out.println(sameReference);
        System.out.println(serializable == object);
        System.out.println(compound);
        System.out.println(primitiveEquals);
        System.out.println(negated);
        System.out.println(booleanUnboxed);
    }
}
