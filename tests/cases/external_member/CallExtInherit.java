class CallExtInherit extends AExtMiddle {
    public CallExtInherit() {
        super();
    }

    public String hello() {
        return "local-override";
    }

    String viaImplicit() {
        return hello();
    }

    String viaThis() {
        return this.hello();
    }

    String viaSuper() {
        return super.hello();
    }

    int viaArgs() {
        return add(2, 3);
    }

    int viaMiddle() {
        return middleValue();
    }

    public static void main(String[] args) {
        CallExtInherit obj = new CallExtInherit();
        System.out.println(obj.viaImplicit());
        System.out.println(obj.viaThis());
        System.out.println(obj.viaSuper());
        System.out.println(obj.viaArgs());
        System.out.println(obj.viaMiddle());
    }
}
