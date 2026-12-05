public class LoopTrueReturn {
    public static int first(int n) {
        while (true) {
            return n;
        }
    }

    public static void main(String[] args) {
        System.out.println(first(7));
    }
}
