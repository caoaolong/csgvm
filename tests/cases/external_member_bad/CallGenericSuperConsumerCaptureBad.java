public class CallGenericSuperConsumerCaptureBad {
    public static void main(String[] args) {
        AGenericVariance.superStringBox().consume(new AStringConsumer());
    }
}
