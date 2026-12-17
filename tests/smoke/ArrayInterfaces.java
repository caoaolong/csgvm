import java.io.Serializable;
import java.lang.Cloneable;

public class ArrayInterfaces {
    Serializable sf;
    Cloneable cf;
    int score;

    static Serializable makeSer(boolean flag) {
        return flag ? new int[2] : new String[2];
    }

    static Cloneable makeClo(boolean flag) {
        return flag ? new int[2] : new byte[2];
    }

    static int takeSer(Serializable s) {
        return s == null ? 0 : 1;
    }

    static int takeClo(Cloneable c) {
        return c == null ? 0 : 1;
    }

    ArrayInterfaces(Serializable s, Cloneable c) {
        this.score = takeSer(s) + takeClo(c);
    }

    int branchLocal(boolean flag) {
        Serializable s = null;
        if (flag) {
            s = new int[2];
        } else {
            s = new String[2];
        }
        return takeSer(s);
    }

    int branchField(boolean flag) {
        if (flag) {
            this.sf = new int[2];
        } else {
            this.sf = new String[2];
        }
        this.cf = flag ? new int[2] : new byte[2];
        return takeSer(this.sf) + takeClo(this.cf);
    }

    int casts(boolean flag) {
        int[] a = new int[1];
        String[] b = new String[1];
        Serializable s = (Serializable)a;
        Cloneable c = (Cloneable)b;
        int n = 0;
        if (a instanceof Serializable) {
            n = n + 1;
        }
        if (b instanceof Cloneable) {
            n = n + 1;
        }
        return n + takeSer(s) + takeClo(c);
    }

    public static void main(String[] args) {
        int[] ia = new int[3];
        String[] sa = new String[2];
        Serializable s1 = ia;
        Serializable s2 = sa;
        Cloneable c1 = ia;
        Cloneable c2 = sa;
        System.out.println(s1 != null);
        System.out.println(s2 != null);
        System.out.println(c1 != null);
        System.out.println(c2 != null);
        System.out.println(makeSer(true) != null);
        System.out.println(makeClo(false) != null);

        ArrayInterfaces h = new ArrayInterfaces(ia, sa);
        System.out.println(h.score);
        System.out.println(h.branchLocal(true));
        System.out.println(h.branchField(false));
        System.out.println(h.casts(true));
        System.out.println(takeSer(true ? new int[1] : new String[1]));
        System.out.println(takeClo(false ? new int[1] : new byte[1]));
        System.out.println(
            new ArrayInterfaces(true ? new int[1] : new String[1],
                                false ? new int[1] : new byte[1]).score);
    }
}