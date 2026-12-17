class TwrFR2 implements AutoCloseable {
    int id;
    TwrFR2(int id) { this.id = id; System.out.println("open " + id); }
    public void close() { System.out.println("close " + id); }
}
class TwrFBoom2 extends RuntimeException { }

public class TryWithResourcesFinally {
    static void normal() {
        try (TwrFR2 a = new TwrFR2(1)) {
            System.out.println("normal body");
        } finally {
            System.out.println("normal finally");
        }
    }
    static void thrownCaught() {
        try (TwrFR2 a = new TwrFR2(2)) {
            System.out.println("throw body");
            throw new TwrFBoom2();
        } catch (TwrFBoom2 e) {
            System.out.println("throw catch");
        } finally {
            System.out.println("throw finally");
        }
    }
    static void thrownUncaught() {
        try (TwrFR2 a = new TwrFR2(3)) {
            throw new TwrFBoom2();
        } finally {
            System.out.println("uncaught finally");
        }
    }
    public static void main(String[] args) {
        normal();
        thrownCaught();
        try {
            thrownUncaught();
        } catch (TwrFBoom2 e) {
            System.out.println("main caught");
        }
    }
}