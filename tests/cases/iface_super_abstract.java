interface VAbs {
    String m();
}

class SuperAbstract implements VAbs {
    public String m() { return "ok"; }
    String f() { return VAbs.super.m(); }
}
