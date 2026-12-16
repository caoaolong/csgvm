public class CallCtorArg {
    public static void main(String[] args) {
        AMemberBadApi a = new AMemberBadApi("x");
        System.out.println(a.value);
    }
}
