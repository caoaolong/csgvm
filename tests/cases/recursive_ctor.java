public class RecursiveCtor {
    public static void main(String[] args) {
        System.out.println(1);
    }
}

class Loop {
    Loop(int x) { this(x); }
}
