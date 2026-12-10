class TryFinallyReturn {
    public static int f() {
        try {
            return 1;
        } finally {
            System.out.println(2);
        }
    }
    public static void main(String[] args) {
        System.out.println(f());
    }
}
