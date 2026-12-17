class S5fInner {
    int v;

    S5fInner(int v) {
        this.v = v;
    }
}

class S5fBase {
    int v;

    S5fBase(int v) {
        this.v = v;
    }
}

public class CtorUninit extends S5fBase {
    CtorUninit(boolean flag, int x) {
        super(new S5fInner(flag ? x : x + 2).v + (flag ? 1 : 3));
    }

    CtorUninit(int x) {
        this(x > 0, x + 7);
    }

    CtorUninit(boolean flag, long x) {
        super(flag ? (int)x : (int)(x + 1));
        if (flag) {
            this.v = this.v + 1;
        } else {
            this.v = this.v + 2;
        }
    }

    CtorUninit(boolean flag, int x, int y) {
        super(flag ? x : y);
        try {
            if (flag) {
                throw new RuntimeException();
            }
            this.v = this.v + 10;
        } catch (RuntimeException e) {
            this.v = -1;
        }
    }

    public static void main(String[] args) {
        System.out.println(new CtorUninit(true, 4).v);
        System.out.println(new CtorUninit(5).v);
        System.out.println(new CtorUninit(false, 10L).v);
        System.out.println(new CtorUninit(true, 2, 9).v);
        System.out.println(new CtorUninit(false, 2, 9).v);
    }
}