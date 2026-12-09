public class LoopBackedge {
    static int countdown(int n) {
        while (n > 0) { n = n - 1; }
        return n;
    }

    static int firstPos(int n) {
        while (n > 0) { return n; }
        return 0;
    }

    static int pick(int n) {
        if (n > 0) { return 1; } else { return 2; }
    }

    static int after(int n) {
        if (n > 0) { n = n + 1; } else { return 2; }
        return n;
    }

    public static void main(String[] args) {
        System.out.println(countdown(3));
        System.out.println(firstPos(7));
        System.out.println(firstPos(-1));
        System.out.println(pick(1));
        System.out.println(pick(-1));
        System.out.println(after(5));
        System.out.println(after(-5));
    }
}
