class TernaryBoxConvert {
    static int id(int x) {
        return x;
    }

    static long asLong(long x) {
        return x;
    }

    static int ternaryReturn(boolean c, Integer x) {
        return c ? 1 : x;
    }

    static long widenedReturn(boolean c, Integer x) {
        return c ? 2L : x;
    }

    static Number externalNumber() {
        return 5L;
    }

    public static void main(String[] args) {
        Integer ten = 10;
        Long twenty = 20L;
        Boolean yes = true;
        Boolean no = false;

        int first = true ? 1 : ten;
        int second = false ? 1 : ten;
        long third = true ? 2L : ten;
        long fourth = false ? 2L : twenty;

        Integer boxedFirst = true ? 3 : ten;
        Long boxedWidened = true ? 4 : twenty;

        Number numberValue = 30;
        Number numberFromPrimitive = true ? 3 : numberValue;
        Number numberFromWrapper = false ? 4 : numberValue;

        boolean boolFirst = true ? yes : false;
        Boolean boxedBool = false ? true : no;

        int argument = id(false ? 5 : ten);
        long widenedArgument = asLong(true ? 6 : ten);
        int returned = ternaryReturn(false, ten);
        long widenedReturned = widenedReturn(true, ten);
        Number flowSensitiveMerge =
            args.length == 0 ? numberValue : externalNumber();

        System.out.println(first);
        System.out.println(second);
        System.out.println(third);
        System.out.println(fourth);
        System.out.println(boxedFirst.intValue());
        System.out.println(boxedWidened.longValue());
        System.out.println(numberFromPrimitive.intValue());
        System.out.println(numberFromWrapper.intValue());
        System.out.println(boolFirst);
        System.out.println(boxedBool.booleanValue());
        System.out.println(argument);
        System.out.println(widenedArgument);
        System.out.println(returned);
        System.out.println(widenedReturned);
        System.out.println(flowSensitiveMerge.intValue());
    }
}
