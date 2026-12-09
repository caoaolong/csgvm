public class Concat {
    static String tag(int n) {
        return "[" + n + "]";
    }

    public static void main(String[] args) {
        int n = 42;
        String name = "csgvm";
        boolean ok = n > 0;

        System.out.println("n=" + n + ", name=" + name + "!");
        System.out.println(name + n);
        System.out.println(n + name);
        System.out.println("ok=" + ok);
        System.out.println(tag(7));

        System.out.println("a" + 1 + 2);
        System.out.println(1 + 2 + "a");

        String s = name + "-" + n;
        System.out.println(s);
        System.out.println(s + s);

        for (int i = 0; i < 3; i = i + 1) {
            System.out.println("i=" + i + tag(i));
        }
    }
}
