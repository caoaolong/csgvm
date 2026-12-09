public class IfaceMissing {
    public static void main(String[] args) {
        System.out.println(1);
    }
}

interface KTask {
    void run(int times);
}

class KIncomplete implements KTask {
    public void stop() { }
}
