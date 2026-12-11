public class ForeachArray {
    public static void main(String[] args) {
        int[] a = new int[3];
        a[0] = 10;
        a[1] = 20;
        a[2] = 30;
        int sum = 0;
        for (int x : a) {
            sum = sum + x;
        }
        System.out.println(sum);

        String[] s = new String[2];
        s[0] = "a";
        s[1] = "b";
        for (String t : s) {
            System.out.println(t);
        }
    }
}
