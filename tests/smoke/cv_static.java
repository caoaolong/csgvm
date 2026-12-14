/* javac 会给 static final 写 ConstantValue；csgv Prepare 须能读到 */
class CvStatic {
    static final int X = 7;
    static final long Y = 100L;
    static final String S = "ok";
    static final float F = 1.5f;
    static final double D = 2.5;

    public static void main(String[] args) {
        System.out.println(X);
        System.out.println(Y);
        System.out.println(S);
        System.out.println(F);
        System.out.println(D);
    }
}
