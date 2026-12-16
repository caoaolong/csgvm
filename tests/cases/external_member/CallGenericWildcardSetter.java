public class CallGenericWildcardSetter {
    public static void main(String[] args) {
        AGenericVariance.extendsStringBox().set(null);
        AGenericVariance.extendsStringBox().setPair(null);
        AGenericVariance.extendsStringBox().consume(null);
        AGenericVariance.extendsStringBox().consumeSuper(new AObjectConsumer());
        AGenericVariance.superStringBox().set("written");
        System.out.println(1);
    }
}
