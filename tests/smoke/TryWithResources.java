class TwrRes implements AutoCloseable {
    int id;
    TwrRes(int id) {
        this.id = id;
        System.out.println("open " + id);
    }
    public void close() {
        System.out.println("close " + id);
    }
}
class TwrBoom extends RuntimeException { }

public class TryWithResources {
    static int retTry() {
        try (TwrRes a = new TwrRes(1); TwrRes b = new TwrRes(2)) {
            System.out.println("body");
            return 7;
        }
    }

    static int loopTry() {
        int s = 0;
        for (int i = 0; i < 3; i++) {
            try (TwrRes a = new TwrRes(10 + i)) {
                if (i == 1) continue;
                if (i == 2) break;
                s += 1;
            }
        }
        return s;
    }

    static int throwTry() {
        try (TwrRes a = new TwrRes(20); TwrRes b = new TwrRes(21)) {
            throw new TwrBoom();
        } catch (TwrBoom e) {
            System.out.println("caught");
            return 5;
        }
    }

    static int initFail() {
        try (TwrRes a = new TwrRes(30); TwrRes b = badOpen()) {
            return 0;
        } catch (TwrBoom e) {
            System.out.println("init caught");
            return 6;
        }
    }
    static TwrRes badOpen() {
        throw new TwrBoom();
    }

    public static void main(String[] args) {
        System.out.println("ret=" + retTry());
        System.out.println("loop=" + loopTry());
        System.out.println("throw=" + throwTry());
        System.out.println("init=" + initFail());
    }
}