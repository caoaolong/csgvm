public class CallCtorPrivate {
    public static void main(String[] args) {
        AMemberBadApi a = new AMemberBadApi("secret", 1);
        System.out.println(a.value);
    }
}
