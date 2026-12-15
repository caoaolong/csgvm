class CharBasic {
    static char held;

    static char echo(char c) {
        return c;
    }

    public static void main(String[] args) {
        char unicode = '\u0041';
        System.out.println(unicode);
        System.out.println(echo('Z'));

        held = 'Q';
        System.out.println(held);

        String s = "bc";
        char first = s.charAt(0);
        System.out.println(first);
        System.out.println(s.charAt(1));

        /* char 在算术表达式中按 Java 数值提升为 int。 */
        System.out.println('A' + 1);

        try {
            s.charAt(9);
        } catch (StringIndexOutOfBoundsException e) {
            System.out.println("high");
        }

        try {
            s.charAt(-1);
        } catch (StringIndexOutOfBoundsException e) {
            System.out.println("negative");
        }
    }
}
