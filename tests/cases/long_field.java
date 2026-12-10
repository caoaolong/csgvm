public class LongField {
    public static long s = 100L;
    public long x = 20L;

    public static void main(String[] args) {
        System.out.println(s);
        s = s + 1L;
        System.out.println(s);
        LongField o = new LongField();
        System.out.println(o.x);
        o.x = o.x * 2L;
        System.out.println(o.x);
    }
}
