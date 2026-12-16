/*
 * 双类型参数夹具：用于验证嵌套参数化签名中的多个类型变量替换。
 * 该源码由真实 javac 编译为 Java 8 class 后随测试提交。
 */
public class AGenericPair<L, R> {
    public L left;
    public R right;

    public AGenericPair(L left, R right) {
        this.left = left;
        this.right = right;
    }

    public L getLeft() {
        return left;
    }

    public R getRight() {
        return right;
    }
}
