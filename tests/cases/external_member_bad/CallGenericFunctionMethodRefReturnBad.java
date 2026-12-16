public class CallGenericFunctionMethodRefReturnBad {
    static int lengthOf(String value) {
        return value.length();
    }

    public static void main(String[] args) {
        AGenericVariance.stringStringMapper()
                .map(CallGenericFunctionMethodRefReturnBad::lengthOf);
    }
}
