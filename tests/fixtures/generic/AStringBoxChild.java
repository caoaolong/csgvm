/* 多级 raw 子类：验证泛型实参沿中间父类链继续映射。 */
public class AStringBoxChild extends AStringBox {
    public AStringBoxChild(String value) {
        super(value);
    }
}
