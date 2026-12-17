public class twr_not_autocloseable {
    public static void main(String[] args) {
        try (String s = "x") {
            System.out.println(s);
        }
    }
}