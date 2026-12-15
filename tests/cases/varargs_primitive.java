class VarargsPrimitive {
    static int sumByte(byte... xs) {
        int s = 0;
        for (byte x : xs) {
            s = s + x;
        }
        return s;
    }

    static int sumShort(short... xs) {
        int s = 0;
        for (short x : xs) {
            s = s + x;
        }
        return s;
    }

    static int sumChar(char... xs) {
        int s = 0;
        for (char x : xs) {
            s = s + x;
        }
        return s;
    }

    static long sumLong(long... xs) {
        long s = 0;
        for (long x : xs) {
            s = s + x;
        }
        return s;
    }

    static float sumFloat(float... xs) {
        float s = 0;
        for (float x : xs) {
            s = s + x;
        }
        return s;
    }

    static double sumDouble(double... xs) {
        double s = 0;
        for (double x : xs) {
            s = s + x;
        }
        return s;
    }

    public static void main(String[] args) {
        byte b = 1;
        short sh = 2;
        char c = 'A';

        System.out.println(sumByte(b, (byte) 3, (byte) 100));
        System.out.println(sumShort(sh, (short) 4, (short) 1000));
        System.out.println(sumChar(c, 'B'));
        System.out.println(sumLong(b, 2, 3L));
        System.out.println(sumFloat(1, 2.5f));
        System.out.println(sumDouble(1, 2.5f, 3.0));

        byte[] arr = new byte[2];
        arr[0] = 5;
        arr[1] = 6;
        System.out.println(sumByte(arr));
        System.out.println(sumByte());
    }
}
