class TernaryNumberUnboxBad {
    public static void main(String[] args) {
        Number number = 1;
        int invalid = true ? 1 : number;
        System.out.println(invalid);
    }
}
