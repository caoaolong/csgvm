/*
 * 泛型父类夹具：类型参数 T 同时用于字段、构造器、取值和赋值方法。
 * 该源码由真实 javac 编译为 class 后随测试提交，csgc 不支持声明泛型。
 */
public class AGenericBox<T> {
    public T value;

    public AGenericBox(T value) {
        this.value = value;
    }

    public T get() {
        return value;
    }

    public void set(T value) {
        this.value = value;
    }

    public void setPair(AGenericPair<T, T> pair) {
    }

    public void consume(AGenericConsumer<T> consumer) {
    }

    public void consumeNow(AGenericConsumer<T> consumer) {
        consumer.accept(value);
    }

    public void consumeSuper(AGenericConsumer<? super T> consumer) {
    }

    public String mapString(AGenericFunction<T, String> function) {
        return function.apply(value);
    }

    public <X> X mapPoly(AGenericFunction<T, X> function) {
        return function.apply(value);
    }
}
