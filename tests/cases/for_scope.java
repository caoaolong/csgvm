public class ForScope {
    public static void main(String[] args) {
        for (int j = 0; j < 3; j = j + 1) {
            System.out.println(j);
        }
        System.out.println(j);
    }
}
