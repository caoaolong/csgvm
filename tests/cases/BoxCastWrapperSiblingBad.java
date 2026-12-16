class BoxCastWrapperSiblingBad {
    public static void main(String[] args) {
        Integer number = 10;
        Long invalid = (Long) number;
        System.out.println(invalid);
    }
}
