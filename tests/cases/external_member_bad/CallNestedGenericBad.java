public class CallNestedGenericBad {
    public static void main(String[] args) {
        AStringNestedBox box = new AStringNestedBox("x");
        box.acceptInt(box.make("left").getLeft());
    }
}
