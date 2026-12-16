class InvokeBoolToIntBad {
    static int pick(int n) {
        return n;
    }

    void test() {
        pick(true);
    }
}
