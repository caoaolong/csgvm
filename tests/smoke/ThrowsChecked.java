class ChkE1 extends Exception { }
class ChkE2 extends ChkE1 { }
class UnchkE extends RuntimeException { }

public class ThrowsChecked {
    static void mayThrow(int k) throws ChkE1 {
        if (k == 0) throw new ChkE1();
        if (k == 1) throw new ChkE2();
        if (k == 2) throw new UnchkE();
    }

    static void qualifiedThrows() throws java.lang.Exception {
        throw new java.lang.Exception();
    }

    static int catchIt(int k) {
        try {
            mayThrow(k);
            return 0;
        } catch (ChkE1 e) {
            return k + 1;
        } catch (UnchkE e) {
            return 9;
        }
    }

    static int catchQualified() {
        try {
            qualifiedThrows();
            return 0;
        } catch (java.lang.Exception e) {
            return 4;
        }
    }

    public static void main(String[] args) {
        System.out.println(catchIt(0));
        System.out.println(catchIt(1));
        System.out.println(catchIt(2));
        System.out.println(catchQualified());
    }
}