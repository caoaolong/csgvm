public class CallNestedGeneric {
    public static void main(String[] args) {
        AStringNestedBox box = new AStringNestedBox("initial");

        System.out.println(box.make("left").getLeft().length());
        System.out.println(box.make("left").getRight().length());
        System.out.println(box.fieldPair.left.length());
        System.out.println(box.fieldPair.right.length());
    }
}
