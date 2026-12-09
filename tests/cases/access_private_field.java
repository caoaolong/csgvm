public class AccessPrivateField {
    public static void main(String[] args) {
        Vault v = new Vault();
        System.out.println(v.secret);
    }
}

class Vault {
    private int secret = 42;
}
