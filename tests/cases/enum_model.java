public class enum_model {
    public static void main(String[] args) {
        System.out.println(Color.RED.name() + " " + Color.GREEN.ordinal() + " " + Color.valueOf("BLUE").v);
        System.out.println(Color.RED.toString() + " " + Color.GREEN.f() + " " + Color.sv);
        Color[] cs = Color.values();
        System.out.println(cs.length + " " + cs[1].ordinal() + " " + cs[2].v);
        boolean caught = false;
        try {
            Color.valueOf("NOPE");
        } catch (IllegalArgumentException e) {
            caught = true;
        }
        System.out.println(caught);
        System.out.println(Color.valueOf("GREEN") == Color.GREEN);
    }
}

enum Color {
    RED, GREEN(2) {
        int f() { return 9; }
    }, BLUE(3);

    static int sv = 5;
    int v;

    Color() {
        this(1);
    }

    Color(int v) {
        this.v = v;
    }

    int f() {
        return v;
    }
}