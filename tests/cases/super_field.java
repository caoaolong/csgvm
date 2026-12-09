public class SuperField {
    public static void main(String[] args) {
        SSub b = new SSub();
        System.out.println(b.get());
        System.out.println(b.x);
        System.out.println(b.superX());
        b.setSuper(7);
        System.out.println(b.superX());
        System.out.println(b.x);
    }
}

class SBase {
    int x = 1;
}

class SSub extends SBase {
    int x = 2;
    int superX() { return super.x; }
    void setSuper(int v) { super.x = v; }
    int get() { return x; }
}
