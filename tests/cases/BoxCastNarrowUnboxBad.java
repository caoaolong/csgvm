class BoxCastNarrowUnboxBad {
    public static void main(String[] args) {
        Integer number = 10;
        byte invalid = (byte) number;
        System.out.println(invalid);
    }
}
