class ControlFlowMerge {
    public static void main(String[] args) {
        boolean chooseFirst = args.length == 0;

        ControlFlowValue value = null;
        if (chooseFirst) {
            value = new ControlFlowA();
        } else {
            value = new ControlFlowB();
        }
        System.out.println(value.get());

        Number number = null;
        if (chooseFirst) {
            number = 3;
        } else {
            number = 5L;
        }
        System.out.println(number.intValue());

        ControlFlowBase base = null;
        if (chooseFirst) {
            base = new ControlFlowCircle();
        } else {
            base = new ControlFlowSquare();
        }
        System.out.println(base.tag());
    }
}

interface ControlFlowValue {
    int get();
}

class ControlFlowA implements ControlFlowValue {
    public int get() {
        return 1;
    }
}

class ControlFlowB implements ControlFlowValue {
    public int get() {
        return 2;
    }
}

abstract class ControlFlowBase {
    abstract int value();

    int tag() {
        return value() + 100;
    }
}

class ControlFlowCircle extends ControlFlowBase {
    int value() {
        return 10;
    }
}

class ControlFlowSquare extends ControlFlowBase {
    int value() {
        return 20;
    }
}
