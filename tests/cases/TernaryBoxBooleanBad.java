class TernaryBoxBooleanBad {
    public static void main(String[] args) {
        Integer number = 1;
        boolean invalid = true ? number : false;
        System.out.println(invalid);
    }
}
