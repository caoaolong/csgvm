public class SyncThrow {
    static int released;

    public static void main(String[] args) {
        Lock2 lock = new Lock2();
        try {
            synchronized (lock) {
                System.out.println(1);
                throw new RuntimeException();
            }
        } catch (RuntimeException e) {
            System.out.println(2);
        }
        /* 再进同一把锁：若异常路径未 monitorexit，教学 VM 仍应能再 enter */
        synchronized (lock) {
            released = 1;
            System.out.println(released);
        }
    }
}

class Lock2 {
}
