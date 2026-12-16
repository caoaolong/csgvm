public class CallGenericPolyLambdaSuperBoundBad {
    public static void main(String[] args) {
        AGenericVariance.superStringBox().consumeNow(x -> {
            System.out.println(x.length());
        });
    }
}
