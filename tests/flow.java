public class Flow {
    public static void main(String[] args) {
        int sum = 0;
        int i = 1;
        while (i <= 5) {
            sum = sum + i;
            i = i + 1;
        }
        if (sum > 10) {
            System.out.println(sum);
        } else {
            System.out.println(-1);
        }
    }
}
