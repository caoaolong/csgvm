/* 教学用泛型函数接口：覆盖带返回值的 SAM 类型替换与桥接描述符。 */
public interface AGenericFunction<T, R> {
    R apply(T value);
}
