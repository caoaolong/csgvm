/*
 * 泛型字段写入夹具：包含嵌套参数化字段、extends 只读捕获和 super 可写下界。
 */
public class AGenericWriteFields {
    public AGenericPair<String, String> pair =
        new AGenericPair<String, String>("a", "b");

    public AGenericBox<? extends String> extendsStringBox =
        new AGenericBox<String>("read-only");

    public AGenericBox<? super String> superStringBox =
        new AGenericBox<Object>("lower-bound");
}
