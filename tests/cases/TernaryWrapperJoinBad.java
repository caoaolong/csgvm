class TernaryWrapperJoinBad {
    public static void main(String[] args) {
        Boolean flag = true;
        Integer number = 10;
        Integer invalid = flag ? flag : number;
        System.out.println(invalid);
    }
}
