class ArgPolyMethodBad {
    static void only(String value) {
    }

    public static void main(String[] args) {
        Integer number = 1;
        only(true ? number : 42);
    }
}
