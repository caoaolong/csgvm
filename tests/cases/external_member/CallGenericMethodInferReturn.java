public class CallGenericMethodInferReturn {
    static String decorate(String value) {
        return value.concat("?");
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
    }
}
