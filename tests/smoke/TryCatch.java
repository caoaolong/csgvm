public class TryCatch {
    public static void main(String[] args) {
        try {
            int x = 1 / 0;
            System.out.println(x);
        } catch (ArithmeticException e) {
            System.out.println("arith");
        }
        try {
            throw new RuntimeException("boom");
        } catch (RuntimeException e) {
            System.out.println("runtime");
        }
        int[] a = new int[2];
        try {
            a[5] = 1;
        } catch (ArrayIndexOutOfBoundsException e) {
            System.out.println("aioobe");
        } finally {
            System.out.println("finally");
        }
        try {
            Object o = new int[1];
            String s = (String) o;
            System.out.println(s);
        } catch (ClassCastException e) {
            System.out.println("cce");
        }
    }
}