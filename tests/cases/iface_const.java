public class IfaceConst {
    public static void main(String[] args) {
        System.out.println(CConfig.LIMIT);
        System.out.println(new CNode().local());
        System.out.println(CConfig.NAME);
        CConfig c = new CNode();
        System.out.println(c.base());
        CCounter.total = CCounter.total + 5;
        System.out.println(CCounter.total);
    }
}

interface CConfig {
    int LIMIT = 7;
    String NAME = "cfg";
    int base();
}

class CNode implements CConfig {
    public int base() { return 1; }
    int local() { return LIMIT + base(); }
}

class CCounter {
    static int total = 10;
}
