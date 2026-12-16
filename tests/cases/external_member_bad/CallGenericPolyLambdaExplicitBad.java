public class CallGenericPolyLambdaExplicitBad {
    public static void main(String[] args) {
        AGenericVariance.extendsStringBox().consumeNow((String x) -> {
        });
    }
}
