public class StaticQual {
    public static void main(String[] args) {
        System.out.println(Helper.twice(21));
        System.out.println(Helper.sum(1, 2, 3));
    }
}

class Helper {
    public static int twice(int x) { return x * 2; }
    static int sum(int a, int b, int c) { return a + b + c; }
}
