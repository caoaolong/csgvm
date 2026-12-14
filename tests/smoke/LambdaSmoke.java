/* smoke：仅表达式/块 lambda（无方法引用），避免 javac 插入 java/util/Objects */
interface IntOp {
    int apply(int x);
}

public class LambdaSmoke {
    int field = 10;

    int viaThis(int x) {
        IntOp f = y -> this.field + y;
        return f.apply(x);
    }

    public static void main(String[] args) {
        int base = 3;
        IntOp cap = x -> x + base;
        System.out.println(cap.apply(4));

        LambdaSmoke obj = new LambdaSmoke();
        System.out.println(obj.viaThis(1));

        IntOp square = x -> x * x;
        System.out.println(square.apply(4));
    }
}
