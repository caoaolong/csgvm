/*
 * 将 ANestedBox 的类型变量固定为 String，供 csgc 按外部继承签名解析。
 */
public class AStringNestedBox extends ANestedBox<String> {
    public AStringNestedBox(String initial) {
        super(initial);
    }
}
