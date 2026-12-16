public class CallGenericWildcardWriteBad {
    public static void main(String[] args) {
        AGenericWriteFields fields = new AGenericWriteFields();
        fields.extendsStringBox.value = "blocked";
    }
}
