/* smoke：lambda 先捕获局部、后隐式捕获 this（实例字段读写 / 裸 this / 嵌套 lambda），
   合成方法里的 this 不在 slot 0，HotSpot -Xverify:all 须通过 */
interface IntOp {
    int apply(int x);
}

interface SelfOp {
    LambdaCaptureThis get();
}

public class LambdaCaptureThis {
    int base = 10;
    int hits;

    int run() {
        int k = 3;
        IntOp read = x -> k + base + x;
        IntOp write = x -> { hits = hits + x; base = base + k; return hits; };
        IntOp nested = x -> { IntOp in = y -> k + base + y; return in.apply(x); };
        SelfOp self = () -> this;
        int a = read.apply(1);
        int b = write.apply(2);
        int c = nested.apply(4);
        System.out.println(a);
        System.out.println(b);
        System.out.println(c);
        System.out.println(self.get() == this);
        return base;
    }

    public static void main(String[] args) {
        System.out.println(new LambdaCaptureThis().run());
    }
}
