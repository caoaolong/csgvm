class BoxCastBooleanBad {
    public static void main(String[] args) {
        Integer number = 1;
        boolean invalid = (boolean) number;
        System.out.println(invalid);
    }
}
