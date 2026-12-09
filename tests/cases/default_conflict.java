interface UA {
    default String m() { return "ua"; }
}

interface UB {
    default String m() { return "ub"; }
}

class DefaultConflict implements UA, UB {
}
