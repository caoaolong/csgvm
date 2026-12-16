class BoxUnboxMethodRef {
    static Integer boxed() {
        return 7;
    }

    public static void main(String[] args) {
        BoxIntSupplier supplier = BoxUnboxMethodRef::boxed;
        System.out.println(supplier.get());
    }
}
