/* 第二层具体实参：AStringMiddle -> AGenericMiddle<String> -> AGenericBox<T>。 */
public class AStringMiddle extends AGenericMiddle<String> {
    public AStringMiddle(String value) {
        super(value);
    }
}
