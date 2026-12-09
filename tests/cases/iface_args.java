public class IfaceArgs {
    public static void main(String[] args) {
        QOp add = new QAdd();
        QOp mul = new QMul();
        System.out.println(add.apply(3, 4));
        System.out.println(mul.apply(3, 4));
        System.out.println(add.apply(add.apply(1, 2), mul.apply(3, 3)));
        int total = 0;
        for (int i = 0; i < 3; i = i + 1) {
            total = total + add.apply(i, 10);
        }
        System.out.println(total);
    }
}

interface QOp {
    int apply(int a, int b);
}

class QAdd implements QOp {
    public int apply(int a, int b) { return a + b; }
}

class QMul implements QOp {
    public int apply(int a, int b) { return a * b; }
}
