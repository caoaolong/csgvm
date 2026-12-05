public class Logic {
    public static boolean isEven(int n) {
        return n % 2 == 0;
    }

    public static void main(String[] args) {
        boolean found = false;
        int i = 1;
        for (int j = 0; j < 10; j = j + 1) {
            if (isEven(i) && i > 4) {
                System.out.println(i);
                found = true;
            }
            i = i + 1;
        }
        if (!found) {
            System.out.println(-1);
        }
        System.out.println(found);
        boolean big = i > 6;
        System.out.println(big);
    }
}
