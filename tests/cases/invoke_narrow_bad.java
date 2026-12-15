class InvokeNarrowBad {
    static void takeByte(byte x) {
    }

    static void takeVarargs(byte... xs) {
    }

    public static void main(String[] args) {
        int x = 1;
        takeByte(200);
        takeByte(x);
        takeVarargs((byte) 1, 200);
    }
}
