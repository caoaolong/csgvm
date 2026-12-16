public class CallGenericConsumerCaptureBad {
    public static void main(String[] args) {
        AGenericVariance.extendsStringBox().consume(new AStringConsumer());
    }
}
