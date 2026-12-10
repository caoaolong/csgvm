class TryFinallyUncaught {
    public static void main(String[] args) {
        try {
            throw new RuntimeException();
        } finally {
            System.out.println("fin");
        }
    }
}
