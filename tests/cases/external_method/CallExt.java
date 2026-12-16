public class CallExt {
    public static void main(String[] args) {
        ExtHelper h = new ExtHelper();
        System.out.println(h.twice(21));
        System.out.println(h.add(1, 2));
        System.out.println(h.tag("ok"));
        System.out.println(h.widen(4));
        System.out.println(h.overload(5));
        System.out.println(h.overload("abc"));
    }
}