public class IfElseReturn {
    public static int pick(int n) {
        if (n > 0) {
            return 1;
        } else {
            return 2;
        }
    }

    public static int last(int n) {
        if (n > 0) {
            return 1;
        }
        return 3;
    }

    public static void main(String[] args) {
        System.out.println(pick(1));
        System.out.println(pick(-1));
        System.out.println(last(-1));
    }
}
