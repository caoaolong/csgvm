public class AccessPrivateMethod {
    public static void main(String[] args) {
        Vault2 v = new Vault2();
        System.out.println(v.reveal());
    }
}

class Vault2 {
    private int reveal() { return 42; }
}
