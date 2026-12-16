public class CallGenericWildcardSetterBad {
    public static void main(String[] args) {
        AGenericVariance.extendsStringBox().set("blocked");
    }
}
