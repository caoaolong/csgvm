public class CallGenericPolyCapture {
    static void sink(String value) {
        System.out.println(value);
    }

    static void sinkObject(Object value) {
        System.out.println(value);
    }

    void sinkInstance(String value) {
        System.out.println(value);
    }

    public static void main(String[] args) {
        CallGenericPolyCapture sinker = new CallGenericPolyCapture();

        AGenericVariance.extendsStringBox().consumeNow(x -> {
            System.out.println(x.length());
        });
        AGenericVariance.extendsStringBox().consumeNow(CallGenericPolyCapture::sink);
        AGenericVariance.extendsStringBox().consumeNow(sinker::sinkInstance);

        AGenericVariance.superStringBox().consumeNow(x -> {
        });
        AGenericVariance.superStringBox().consumeNow(CallGenericPolyCapture::sinkObject);
    }
}
