public class SyncReenter {
    int depth;

    synchronized void a() {
        depth = depth + 1;
        System.out.println(depth);
        b();
        depth = depth - 1;
        System.out.println(depth);
    }

    synchronized void b() {
        depth = depth + 1;
        System.out.println(depth);
        depth = depth - 1;
    }

    public static void main(String[] args) {
        SyncReenter s = new SyncReenter();
        s.a();
        System.out.println("done");
    }
}
