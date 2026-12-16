public class CallGenericFunctionLambdaReturnBad {
    public static void main(String[] args) {
        AGenericVariance.stringStringMapper().map(x -> x.length());
    }
}
