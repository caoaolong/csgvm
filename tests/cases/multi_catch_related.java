class NcA extends Exception { }
class NcB extends NcA { }

public class multi_catch_related {
    public static void main(String[] args) {
        try {
            System.out.println("x");
        } catch (NcA | NcB e) {
            System.out.println("y");
        }
    }
}