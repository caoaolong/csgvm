class CallIfaceInherit extends AIContractBase {
    public int code() {
        return 42;
    }

    public static void main(String[] args) {
        System.out.println(new CallIfaceInherit().code());
    }
}
