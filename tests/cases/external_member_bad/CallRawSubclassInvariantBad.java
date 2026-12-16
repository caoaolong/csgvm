public class CallRawSubclassInvariantBad {
    public static void main(String[] args) {
        AGenericVariance.acceptStringBox(new AObjectBoxSub("x"));
    }
}
