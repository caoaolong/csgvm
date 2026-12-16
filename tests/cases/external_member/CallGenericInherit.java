public class CallGenericInherit {
    public static void main(String[] args) {
        AStringBox box = new AStringBox("hello");
        System.out.println(box.get().length());
        box.set("generic");
        System.out.println(box.value.length());
        box.value = "field";
        System.out.println(box.get());
    }
}
