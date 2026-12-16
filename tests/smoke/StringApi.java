class StringApi {
    public static void main(String[] args) {
        String s = "abcabc";

        System.out.println(s.substring(0));
        System.out.println(s.substring(2));
        System.out.println(s.substring(1, 4));
        System.out.println("[" + s.substring(3, 3) + "]");

        System.out.println(s.indexOf('a'));
        System.out.println(s.indexOf('a', 1));
        System.out.println(s.indexOf('z'));
        System.out.println(s.indexOf('c', 4));
        System.out.println(s.indexOf('a', -5));

        System.out.println("xy".concat("z"));
        System.out.println("xy".concat(""));
        System.out.println("".concat("abc"));

        try {
            s.substring(-1);
        } catch (StringIndexOutOfBoundsException e) {
            System.out.println("bad-begin");
        }

        try {
            s.substring(0, 99);
        } catch (StringIndexOutOfBoundsException e) {
            System.out.println("bad-end");
        }

        try {
            s.substring(4, 2);
        } catch (StringIndexOutOfBoundsException e) {
            System.out.println("bad-range");
        }

        try {
            String x = "x";
            x.concat(null);
        } catch (NullPointerException e) {
            System.out.println("concat-null");
        }
    }
}
