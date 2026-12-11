public class AssertBasic {
    public static void main(String[] args) {
        assert 1 == 1;
        System.out.println("ok");
        assert 1 == 0;
        System.out.println("unreachable");
    }
}
