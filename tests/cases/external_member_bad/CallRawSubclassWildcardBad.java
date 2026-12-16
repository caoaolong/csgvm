public class CallRawSubclassWildcardBad {
    public static void main(String[] args) {
        AGenericVariance.acceptExtendsString(new AObjectBoxSub("x"));
    }
}
