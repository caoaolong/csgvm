interface VBase {
    default String m() { return "vb"; }
}

interface VMid extends VBase {
}

class SuperQual implements VMid {
    String f() { return VBase.super.m(); }
}
