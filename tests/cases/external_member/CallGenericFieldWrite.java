public class CallGenericFieldWrite {
    public static void main(String[] args) {
        AGenericWriteFields fields = new AGenericWriteFields();

        fields.pair.left = "left";
        fields.pair.right = "right";
        System.out.println(fields.pair.left.length());
        System.out.println(fields.pair.right.length());

        fields.superStringBox.value = "written";
        System.out.println(fields.superStringBox.value.length());

        fields.extendsStringBox.value = null;
    }
}
