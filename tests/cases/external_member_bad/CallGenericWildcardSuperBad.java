public class CallGenericWildcardSuperBad {
    public static void main(String[] args) {
        AGenericVariance.acceptSuperPair(AGenericVariance.stringBox());
    }
}
