public class CallGenericWildcardBoundBad {
    public static void main(String[] args) {
        AGenericVariance.acceptExtendsPair(AGenericVariance.stringBox());
    }
}
