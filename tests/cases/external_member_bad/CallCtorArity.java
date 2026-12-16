public class CallCtorArity {
    public static void main(String[] args) {
        AMemberBadApi a = new AMemberBadApi(1, 2, 3);
        System.out.println(a.value);
    }
}
