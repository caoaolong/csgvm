public class CallGenericFunctionReturn {
    static String decorate(String value) {
        return value.concat("?");
    }

    static String stringify(Object value) {
        return "s";
    }

    public static void main(String[] args) {
        String lambdaResult = AGenericVariance.stringStringMapper()
                .map(x -> x.concat("!"));
        System.out.println(lambdaResult);

        String refResult = AGenericVariance.stringStringMapper()
                .map(CallGenericFunctionReturn::decorate);
        System.out.println(refResult);

        Object covariantLambda = AGenericVariance.stringObjectMapper()
                .map(x -> x.concat("!"));
        System.out.println(covariantLambda);

        Object covariantRef = AGenericVariance.stringObjectMapper()
                .map(CallGenericFunctionReturn::decorate);
        System.out.println(covariantRef);

        String superLambdaResult = AGenericVariance.superStringMapper()
                .map(x -> "s");
        System.out.println(superLambdaResult);

        String superRefResult = AGenericVariance.superStringMapper()
                .map(CallGenericFunctionReturn::stringify);
        System.out.println(superRefResult);
    }
}
