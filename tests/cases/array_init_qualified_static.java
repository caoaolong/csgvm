public class array_init_qualified_static {
    static class Consts {
        static final String A = "a";
        static final String B = "b";
    }

    static String[] values() {
        return new String[] { Consts.A, Consts.B };
    }

    public static void main(String[] args) {
        String[] v = values();
        System.out.println(v.length + ":" + v[0] + v[1]);
    }
}
