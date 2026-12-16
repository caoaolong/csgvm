public class AMemberBox extends AMemberBase {
    public int n;
    public String text;
    public static int total;

    public AMemberBox() {
        this.n = 1;
        this.text = "empty";
    }

    public AMemberBox(int n) {
        this.n = n;
        this.text = "int";
    }

    public AMemberBox(int n, String text) {
        this.n = n;
        this.text = text;
    }

    public AMemberBox(int base, String text, boolean fromBase) {
        super(base);
        this.text = text;
    }

    public static int scale(int x) {
        return x * 2;
    }

    public static String scale(String text) {
        return text + "!";
    }

    public int labelLength() {
        return text.length();
    }
}
