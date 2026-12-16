public class CallGenericFieldBad {
    public static void main(String[] args) {
        AStringBox box = new AStringBox("x");
        box.value = 1;
    }
}
