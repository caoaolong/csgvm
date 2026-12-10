public class InstanceofFail {
    public static void main(String[] args) {
        ICFailSub s = (ICFailSub) new ICFailBase();
        System.out.println(s.n);
    }
}
class ICFailBase { int n; }
class ICFailSub extends ICFailBase {}