public class CallRawSubclassGeneric {
    public static void main(String[] args) {
        AStringBox box = new AStringBox("x");
        AGenericVariance.acceptStringBox(box);
        AGenericVariance.acceptExtendsObject(new AStringBoxChild("y"));
        AGenericVariance.acceptSuperString(new AStringBox("z"));
        AGenericVariance.acceptStringId(new AStringId());
        System.out.println(1);
    }
}
