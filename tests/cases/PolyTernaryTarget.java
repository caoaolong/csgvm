class PolyTernaryTarget {
    static PolyTarget initialized = true ? new PolyA() : new PolyB();
    static PolyTarget assignedField;

    static PolyTarget choose(boolean condition, PolyTarget a, PolyTarget b) {
        return condition ? a : b;
    }

    public static void main(String[] args) {
        PolyA a = new PolyA();
        PolyB b = new PolyB();

        PolyTarget local = true ? a : b;
        PolyBase base = false ? a : b;
        PolyTarget assigned = b;
        assigned = false ? a : b;
        assignedField = true ? b : a;
        PolyTarget returned = choose(false, a, b);

        System.out.println(local.tag());
        System.out.println(base.kind());
        System.out.println(assigned.tag());
        System.out.println(assignedField.tag());
        System.out.println(returned.tag());
        System.out.println(initialized.tag());
    }
}
