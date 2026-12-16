public class CallGenericArgBad {
    public static void main(String[] args) {
        AStringBox box = new AStringBox("x");
        box.set(1);
    }
}
