public class CallGenericInvariantBad {
    public static void main(String[] args) {
        AGenericVariance.acceptObjectBox(AGenericVariance.stringBox());
    }
}
