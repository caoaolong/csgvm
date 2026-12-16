public class CallGenericPolyCapture {
    static void sink(String value) {
        System.out.println(value);
    }

    static void sinkObject(Object value) {
        System.out.println(value);
    }

    public static void main(String[] args) {
        AGenericVariance.extendsStringBox().consumeNow(x -> {
        });
        AGenericVariance.extendsStringBox().consumeNow(CallGenericPolyCapture::sinkObject);

        AGenericVariance.superStringBox().consumeNow(x -> {
        });
        AGenericVariance.superStringBox().consumeNow(CallGenericPolyCapture::sinkObject);
    }
}
