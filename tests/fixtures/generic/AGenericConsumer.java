/* 教学用函数式消费者：避免依赖 csgv 对 JDK invokedynamic/ Consumer 的支持。 */
public interface AGenericConsumer<T> {
    void accept(T value);
}
