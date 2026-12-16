class ArgPolyNestedBad {
    static void only(String value) {
    }

    public static void main(String[] args) {
        ArgNestedA a = new ArgNestedA();
        ArgNestedB b = new ArgNestedB();
        boolean x = args.length == 0;
        boolean y = args.length != 1;
        only(x ? (y ? a : b) : b);
    }
}

interface ArgNestedValue {
}

class ArgNestedA implements ArgNestedValue {
}

class ArgNestedB implements ArgNestedValue {
}
