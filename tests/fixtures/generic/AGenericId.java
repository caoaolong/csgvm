/*
 * 泛型接口夹具：默认方法签名使用接口类型变量 T。
 * 由真实 javac 编译为 Java 8 class。
 */
public interface AGenericId<T> {
    default T id(T value) {
        return value;
    }
}
