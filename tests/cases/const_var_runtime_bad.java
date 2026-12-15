class ConstVarRuntimeBad {
    public static void main(String[] args) {
        final int n = args.length;
        byte b = n;
        System.out.println(b);
    }
}
