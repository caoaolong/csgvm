class McA extends Exception { }
class McB extends Exception { }
class McC extends Exception { }

public class MultiCatch {
    static int run(int k) {
        try {
            if (k == 0) throw new McA();
            if (k == 1) throw new McB();
            if (k == 2) throw new McC();
            throw new RuntimeException();
        } catch (McA | McB e) {
            return 10 + k;
        } catch (McC | RuntimeException e) {
            return 20 + k;
        }
    }

    public static void main(String[] args) {
        System.out.println(run(0));
        System.out.println(run(1));
        System.out.println(run(2));
        System.out.println(run(3));
    }
}