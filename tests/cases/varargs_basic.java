public class VarargsBasic {
    static int sum(int... xs) {
        int s = 0;
        for (int x : xs) {
            s = s + x;
        }
        return s;
    }

    static String join(String... parts) {
        String r = "";
        for (String p : parts) {
            r = r + p;
        }
        return r;
    }

    public static void main(String[] args) {
        System.out.println(sum());
        System.out.println(sum(1, 2, 3));
        int[] a = new int[2];
        a[0] = 4;
        a[1] = 5;
        System.out.println(sum(a));
        System.out.println(join("x", "y"));
    }
}
