public class CallGenericMethodInferReturn {
    static String decorate(String value) {
        return value.concat("?");
    }

    static int lengthOf(String value) {
        return value.length();
    }

    public static void main(String[] args) {
        String lambdaResult = AGenericVariance.stringBox()
                .mapPoly(x -> x.concat("!"));
        System.out.println(lambdaResult);

        String refResult = AGenericVariance.stringBox()
                .mapPoly(CallGenericMethodInferReturn::decorate);
        System.out.println(refResult);

        Object objectResult = AGenericVariance.stringBox()
                .mapPoly(x -> "o");
        System.out.println(objectResult);

        Integer lengthResult = AGenericVariance.stringBox()
                .mapPoly(x -> x.length());
        System.out.println(lengthResult.intValue());

        Integer lengthRefResult = AGenericVariance.stringBox()
                .mapPoly(CallGenericMethodInferReturn::lengthOf);
        System.out.println(lengthRefResult.intValue());

        Boolean nonEmptyResult = AGenericVariance.stringBox()
                .mapPoly(x -> x.length() > 0);
        System.out.println(nonEmptyResult.booleanValue());
    }
}
