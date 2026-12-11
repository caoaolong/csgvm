class ArrayCheckcastFail {
    public static void main(String[] args) {
        Object o = (Object) new int[1];
        String[] s = (String[]) o;
        System.out.println(s.length);
    }
}
