public class StaticField {
    public static int x = 20;
    public static String msg = "hi";
    public static int z;

    public static void main(String[] args) {
        System.out.println(x + 22);
        System.out.println(msg);
        msg = "ok";
        System.out.println(msg);
        System.out.println(z);
        z = 7;
        System.out.println(z);
    }
}
