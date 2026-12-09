public class PrivateMember {
    private int secret;
    private PrivateMember(int v) { secret = v; }
    public static PrivateMember make(int v) { return new PrivateMember(v); }
    private int twice() { return secret * 2; }
    public int show() { return twice() + secret; }
    public static void main(String[] args) {
        PrivateMember p = make(5);
        System.out.println(p.show());
    }
}
