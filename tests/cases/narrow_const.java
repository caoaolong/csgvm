class NarrowConst {
    public static void main(String[] args) {
        byte b1 = 100;
        byte b2 = -128;
        short s1 = 30000;
        short s2 = -32768;
        char c1 = 65;
        char c2 = 65535;
        byte exprB = 100 + 1;
        char exprC = 'A' + 1;

        System.out.println(b1);
        System.out.println(b2);
        System.out.println(s1);
        System.out.println(s2);
        System.out.println(c1 + 0);
        System.out.println(c2 + 0);
        System.out.println(exprB);
        System.out.println(exprC + 0);
    }
}
