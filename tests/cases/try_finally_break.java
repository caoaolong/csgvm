class TryFinallyBreak {
    public static void main(String[] args) {
        switch (1) {
            case 1:
                try {
                    break;
                } finally {
                    System.out.println(2);
                }
            default:
                System.out.println(0);
        }
    }
}
