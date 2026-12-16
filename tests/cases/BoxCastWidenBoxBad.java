class BoxCastWidenBoxBad {
    public static void main(String[] args) {
        Long invalid = (Long) 22;
        System.out.println(invalid.longValue());
    }
}
