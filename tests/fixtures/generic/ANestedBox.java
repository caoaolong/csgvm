/*
 * 嵌套泛型返回/字段夹具：T 出现在 AGenericPair 的外层实参中。
 * 具体子类 AStringNestedBox 将 T 固定为 String。
 */
public class ANestedBox<T> {
    public AGenericPair<T, String> fieldPair;

    public ANestedBox(T initial) {
        fieldPair = new AGenericPair<T, String>(initial, "field");
    }

    public AGenericPair<T, String> make(T left) {
        return new AGenericPair<T, String>(left, "right");
    }

    public void acceptInt(int value) {
    }
}
