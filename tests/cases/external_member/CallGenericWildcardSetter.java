public class CallGenericWildcardSetter {
    public static void main(String[] args) {
        AGenericVariance.extendsStringBox().set(null);
        AGenericVariance.superStringBox().set("written");
        System.out.println(1);
    }
}
