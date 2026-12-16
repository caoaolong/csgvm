public class CallGenericWildcard {
    public static void main(String[] args) {
        AGenericVariance.acceptExtendsObject(AGenericVariance.stringBox());
        AGenericVariance.acceptSuperString(AGenericVariance.objectBox());
        AGenericVariance.acceptStringPair(AGenericVariance.stringPair());
        System.out.println(1);
    }
}
