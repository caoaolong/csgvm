public class MethodOverload {
    static int f(int x) { return x + 1; }
    static int f(int x, int y) { return x + y; }
    static String f(String s) { return s; }

    public static void main(String[] args) {
        System.out.println(f(1));
        System.out.println(f(2, 3));
        System.out.println(f("hi"));
    }
}
