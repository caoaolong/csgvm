public class CallGenericPolyMethodRefSuperBad {
    static void sink(String value) {
    }

    public static void main(String[] args) {
        AGenericVariance.superStringBox()
                .consumeNow(CallGenericPolyMethodRefSuperBad::sink);
    }
}
