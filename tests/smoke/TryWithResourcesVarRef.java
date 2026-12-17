class TvR2 implements AutoCloseable {
    int id;
    TvR2(int id) { this.id = id; System.out.println("open " + id); }
    public void close() { System.out.println("close " + id); }
}

public class TryWithResourcesVarRef {
    public static void main(String[] args) {
        TvR2 r = new TvR2(1);
        try (r) {
            System.out.println("body");
        }
        System.out.println(r.id);
        try (r) {
            System.out.println("body2");
        }
        System.out.println(r.id);
    }
}