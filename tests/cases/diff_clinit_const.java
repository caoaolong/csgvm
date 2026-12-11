/* L0：static final 走 <clinit>，使用处 getstatic；不依赖 ConstantValue */
class DiffClinitConst {
    static final int X = 7;
    static final long Y = 100L;
    static final String S = "ok";

    public static void main(String[] args) {
        System.out.println(X);
        System.out.println(Y);
        System.out.println(S);
        System.out.println(DiffClinitConst.X + 1);
    }
}
