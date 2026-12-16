/*
 * 多级泛型继承的中间层：把自己的 T 原样传给 AGenericBox<T>。
 * 由真实 javac 编译，csgc 不支持声明泛型类。
 */
public class AGenericMiddle<T> extends AGenericBox<T> {
    public AGenericMiddle(T value) {
        super(value);
    }

    public T middleEcho(T value) {
        return value;
    }
}
