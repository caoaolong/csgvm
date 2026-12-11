class ArrayInstanceof {
    public static void main(String[] args) {
        int[] a = new int[2];
        System.out.println(a instanceof int[]);
        System.out.println(a instanceof Object);
        System.out.println(null instanceof int[]);

        int[][] b = new int[2][3];
        System.out.println(b instanceof int[][]);
        System.out.println(b instanceof Object);

        String[] s = new String[1];
        System.out.println(s instanceof String[]);

        Object o = (Object) a;
        System.out.println(o instanceof int[]);
        System.out.println(o instanceof String[]);

        int[] a2 = (int[]) o;
        System.out.println(a2.length);

        long[] L = new long[1];
        System.out.println(L instanceof long[]);
        float[] f = new float[1];
        System.out.println(f instanceof float[]);
        double[] d = new double[1];
        System.out.println(d instanceof double[]);
    }
}
