class CtorTernary {
    static CtorTernaryA makeA() {
        return new CtorTernaryA();
    }

    static CtorTernaryB makeB() {
        return new CtorTernaryB();
    }

    public static void main(String[] args) {
        CtorTernaryA a = new CtorTernaryA();
        CtorTernaryB b = new CtorTernaryB();
        boolean chooseA = args.length == 0;
        boolean chooseB = args.length != 0;

        CtorTernaryHolder h1 = new CtorTernaryHolder(chooseA ? a : b);
        CtorTernaryHolder h2 = new CtorTernaryHolder(chooseB ? a : b);
        CtorTernaryHolder h3 =
            new CtorTernaryHolder(40, chooseA ? a : b, 300);
        CtorTernaryHolder h4 =
            new CtorTernaryHolder(chooseA ? 1 : 2);
        CtorTernaryHolder h5 = new CtorTernaryHolder(
            chooseA ? (chooseB ? a : b) : b);
        CtorTernaryHolder h6 = new CtorTernaryHolder(
            chooseA ? makeA() : makeB());
        CtorTernaryHolder h7 = new CtorTernaryHolder(
            chooseB ? (CtorTernaryValue) a : b);
        CtorTernaryHolder h8 = new CtorTernaryHolder(
            chooseA ? a.value() : b.value());

        Integer boxedInt = 11;
        int primitiveInt = 22;
        CtorTernaryNumber n1 = new CtorTernaryNumber(
            chooseA ? boxedInt : primitiveInt);
        CtorTernaryNumber n2 = new CtorTernaryNumber(
            chooseB ? boxedInt : primitiveInt);

        System.out.println(h1.value);
        System.out.println(h2.value);
        System.out.println(h3.value);
        System.out.println(h4.value);
        System.out.println(h5.value);
        System.out.println(h6.value);
        System.out.println(h7.value);
        System.out.println(h8.value);
        System.out.println(n1.intValue());
        System.out.println(n2.intValue());
    }
}

interface CtorTernaryValue {
    int value();
}

class CtorTernaryA implements CtorTernaryValue {
    public int value() {
        return 1;
    }
}

class CtorTernaryB implements CtorTernaryValue {
    public int value() {
        return 2;
    }
}

class CtorTernaryHolder {
    int value;

    CtorTernaryHolder(CtorTernaryValue v) {
        this.value = v.value();
    }

    CtorTernaryHolder(String unused) {
        this.value = -1;
    }

    CtorTernaryHolder(int first, CtorTernaryValue v, int last) {
        this.value = first + v.value() + last;
    }

    CtorTernaryHolder(int primitive) {
        this.value = primitive;
    }
}

class CtorTernaryNumber {
    Number value;

    CtorTernaryNumber(Number value) {
        this.value = value;
    }

    int intValue() {
        return value.intValue();
    }
}
