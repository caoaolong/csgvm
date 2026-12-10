class TryCatchFinally {
    public static void main(String[] args) {
        try {
            int x = 1 / 0;
            System.out.println(x);
        } catch (ArithmeticException e) {
            System.out.println("catch");
        } finally {
            System.out.println("finally");
        }
        System.out.println("done");
    }
}
