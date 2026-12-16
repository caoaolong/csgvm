public class CallFieldPrivate {
    public static void main(String[] args) {
        AMemberBadApi a = new AMemberBadApi(1);
        a.secret = 2;
    }
}
