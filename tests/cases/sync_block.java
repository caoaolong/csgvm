public class SyncBlock {
    static int n;

    public static void main(String[] args) {
        Lock lock = new Lock();
        synchronized (lock) {
            n = n + 1;
            System.out.println(n);
        }
        System.out.println(n);
    }
}

class Lock {
}
