class BoxCastBooleanNumericBad {
    public static void main(String[] args) {
        Integer number = 10;
        Boolean invalid = (Boolean) number;
        System.out.println(invalid);
    }
}
