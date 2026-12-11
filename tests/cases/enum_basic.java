public class EnumBasic {
    public static void main(String[] args) {
        System.out.println(Color.RED.name());
        System.out.println(Color.GREEN.ordinal());
        Color[] all = Color.values();
        System.out.println(all.length);
        System.out.println(all[2].name());
    }
}

enum Color {
    RED, GREEN, BLUE
}
