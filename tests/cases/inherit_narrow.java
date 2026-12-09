public class InheritNarrow {
    public static void main(String[] args) {
        NBase b = new NBase();
        NSub s = b;
        System.out.println(1);
    }
}

class NBase {
    int a;
}

class NSub extends NBase {
    int c;
}
