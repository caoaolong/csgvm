public class CallNestedInvariantBad {
    public static void main(String[] args) {
        AGenericVariance.acceptObjectPair(AGenericVariance.stringPair());
    }
}
