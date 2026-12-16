/* 错误实参的 raw 泛型子类：用于验证不能把 Box<Object> 子类当作 Box<String>。 */
public class AObjectBoxSub extends AGenericBox<Object> {
    public AObjectBoxSub(Object value) {
        super(value);
    }
}
