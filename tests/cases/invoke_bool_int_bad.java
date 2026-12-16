public class InvokeBoolIntBad {
    static String pick(boolean x) {
        return "boolean";
    }

    public static void main(String[] args) {
        System.out.println(pick(1));
    }
}
