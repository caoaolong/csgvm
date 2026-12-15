class SwitchConstNames {
    static final int ONE = 1;
    static final int TWO = ONE + 1;
    static final long BASE = 10L;
    static final boolean ENABLED = true;

    public static void main(String[] args) {
        final int n = 2;
        switch (n) {
            case ONE:
                System.out.println(1);
                break;
            case TWO:
                System.out.println(2);
                break;
            default:
                System.out.println(0);
        }

        int k = 2;
        switch (k) {
            case ONE + 1:
                System.out.println(11);
                break;
            default:
                System.out.println(0);
        }

        final boolean localFlag = ENABLED && false;
        final int z = localFlag ? 5 : 6;
        byte zb = z;
        System.out.println(zb);

        final long delta = 20L;
        long total = BASE + delta;
        System.out.println(total);
    }
}
