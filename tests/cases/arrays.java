public class Arrays {
    public static int sum(int[] xs) {
        int i = 0;
        int total = 0;
        while (i < xs.length) {
            total = total + xs[i];
            i = i + 1;
        }
        return total;
    }

    public static void main(String[] args) {
        int[] a = new int[4];
        a[0] = 1;
        a[1] = 2;
        a[2] = 3;
        a[3] = 4;
        System.out.println(a.length);
        System.out.println(sum(a));
        System.out.println(a[2]);
    }
}
