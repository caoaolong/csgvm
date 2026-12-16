class CtorTernary {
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

        System.out.println(h1.value);
        System.out.println(h2.value);
        System.out.println(h3.value);
        System.out.println(h4.value);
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
