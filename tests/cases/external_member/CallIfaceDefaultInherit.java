class CallIfaceDefaultInherit implements AIDefaultApi {
    String viaImplicit() {
        return greet();
    }

    String viaThis() {
        return this.greet();
    }

    public static void main(String[] args) {
        CallIfaceDefaultInherit obj = new CallIfaceDefaultInherit();
        System.out.println(obj.viaImplicit());
        System.out.println(obj.viaThis());
    }
}
