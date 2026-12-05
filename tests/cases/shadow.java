public class Shadow {
    public static void main(String[] args) {
        int x = 1;
        if (x > 0) {
            int x = 2;
            System.out.println(x);
        }
        System.out.println(x);
    }
}
