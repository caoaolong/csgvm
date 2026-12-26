/* 基本块融合编译的差分夹具：覆盖整数/长整型直线算术、本地变量读写、六种比较、
   iinc 负增量、i2l/l2i、常量在左侧的减法、移位（常量计数与变量计数）、
   局部槽复用（long→int）、以及会退化到逐条发射的除法/取余。 */
public class BlockT {
    static long mixLong(long a, int n) {
        long s = 0;
        for (int i = 0; i < n; i++) {
            s += a * 31L + (i & 7);       /* 立即数在右侧 + and */
            s -= 1000L - (long) i;        /* 立即数在左侧的减法 */
            s ^= (s >>> 13);              /* 变量计数移位（计数在寄存器） */
            s |= (long) i << 3;           /* 常量计数移位 */
        }
        return s;
    }

    static int intOps(int n) {
        int h = 1;
        for (int i = 0; i < n; i++) {
            h = h * 1103515245 + 12345;   /* 32 位溢出环绕 */
            h ^= (h >>> 11) & 0x3ff;
            h += i * i - (i << 2);
            if (h < 0) h = -h;            /* 条件分支 + 取负 */
            if ((h & 1) == 0) h += 3;
            else h -= 5;
        }
        return h;
    }

    static int cmpAll(int n) {
        int c = 0;
        for (int i = 0; i < n; i++) {
            if (i == 3) c += 1;
            if (i != 5) c += 2;
            if (i < 7) c += 3;
            if (i >= 9) c += 4;
            if (i > 11) c += 5;
            if (i <= 13) c += 6;
        }
        return c;
    }

    static long slotReuse(int n) {
        long acc = 0;
        for (int i = 0; i < n; i++) {
            long t = (long) i * 3L;       /* 复用槽：先 long */
            acc += t;
            t = 0;
            acc -= t;
            int u = i & 15;               /* 同一槽再放 int 不好构造，这里单列 */
            acc += u;
            acc += (long) u - 1L;
            acc += 7L - (long) u;
            acc += (long) u * 9L;
        }
        return acc;
    }

    static int divMod(int n) {
        int s = 0;
        for (int i = 1; i <= n; i++) {
            s += 100000 / i;              /* 除法不融合，走逐条发射 */
            s += 100000 % i;
        }
        return s;
    }

    static long wideExpr(int n) {
        long a = 1;
        for (int i = 0; i < n; i++) {
            a = a + (long) i * (long) (i + 1) - (long) (i & 3) + 1L;
        }
        return a;
    }

    static int ifZero(int n) {
        int r = 0;
        for (int i = 0; i < n; i++) {
            int z = i & 1;
            if (z == 0) r += i; else r -= i;
            int w = i - i;
            if (w != 0) r += 1000;
        }
        return r;
    }

    static long bigImm(long x, int n) {
        long s = 0;
        for (int i = 0; i < n; i++) {
            s += x * 0x100000001L;                 /* 乘数超出 int32，必须寄存器装载 */
            s -= 0x7FFFFFFFFFFFFFFFL - x;          /* 立即数在左、且超大 */
            s |= x & 0xFFFFFFFF00000000L;          /* 掩码超出 int32 */
        }
        return s;
    }

    public static void main(String[] args) {
        System.out.println("mixLong=" + mixLong(7L, 200000));
        System.out.println("intOps=" + intOps(200000));
        System.out.println("cmpAll=" + cmpAll(50));
        System.out.println("slotReuse=" + slotReuse(100000));
        System.out.println("divMod=" + divMod(3000));
        System.out.println("wideExpr=" + wideExpr(100000));
        System.out.println("ifZero=" + ifZero(100000));
        System.out.println("bigImm=" + bigImm(7L, 100000));
    }
}
