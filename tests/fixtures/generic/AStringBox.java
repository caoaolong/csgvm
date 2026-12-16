/*
 * 具体实参子类：Signature 中记录 extends AGenericBox<String>。
 * csgc 沿这条继承实参链把继承字段/方法中的 T 替换为 String。
 */
public class AStringBox extends AGenericBox<String> {
    public AStringBox(String value) {
        super(value);
    }
}
