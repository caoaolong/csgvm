class CharAt {
    static char echo(char c) {
        return c;
    }

    public static void main(String[] args) {
        System.out.println(echo('Z'));
        String s = "bc";
        System.out.println(s.charAt(0));
        System.out.println(s.charAt(1));
        try {
            s.charAt(9);
        } catch (StringIndexOutOfBoundsException e) {
            System.out.println("oob");
        }
    }
}
