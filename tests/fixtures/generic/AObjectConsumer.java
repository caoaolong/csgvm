/* Object 消费者可作为 Consumer<? super T> 使用点通配符参数。 */
public class AObjectConsumer implements AGenericConsumer<Object> {
    @Override
    public void accept(Object value) {
    }
}
