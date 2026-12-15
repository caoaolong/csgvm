class StringMethods {
    public static void main(String[] args) {
        String a = "abc";
        String same = "abc";
        String concat = "ab" + "c";

        System.out.println(a == same);
        System.out.println(a.length());
        System.out.println(a.equals(concat));
        System.out.println(a.equals("xy"));
        System.out.println(a.equals(null));

        System.out.println(a.equals(args));

        System.out.println(a.hashCode());

        String empty = "";
        System.out.println(empty.length());
        System.out.println(empty.hashCode());
    }
}
