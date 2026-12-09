public class DefaultResolve {
    public static void main(String[] args) {
        System.out.println(new RJoin().m());
        RLeft viaLeft = new RJoin();
        System.out.println(viaLeft.m());
        System.out.println(new RCover().m());
        System.out.println(new RBoth().m());
    }
}

interface RLeft {
    default String m() { return "left"; }
}

interface RRight extends RLeft {
    default String m() { return "right"; }
}

interface RBothI extends RLeft, RRight {
    default String m() { return "both"; }
}

class RJoin implements RLeft, RRight {
}

class RCover implements RLeft, RRight {
    public String m() { return "cover"; }
}

class RBoth implements RBothI {
}
