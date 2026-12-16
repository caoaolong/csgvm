/* 双类型参数夹具：R 既是函数接口返回实参，也是 map 方法的返回类型。 */
public class AGenericMapperBox<T, R> {
    public T value;

    public AGenericMapperBox(T value) {
        this.value = value;
    }

    public R map(AGenericFunction<T, R> function) {
        return function.apply(value);
    }
}
