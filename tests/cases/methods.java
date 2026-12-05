public class Methods {
    public static int add(int a, int b) {
        return a + b;
    }

    public static int fact(int n) {
        if (n <= 1) {
            return 1;
        }
        return n * fact(n - 1);
    }

    public static void main(String[] args) {
        System.out.println(add(20, 22));
        System.out.println(fact(5));
    }
}
