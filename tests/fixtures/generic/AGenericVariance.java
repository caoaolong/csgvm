/*
 * 泛型通配符与不变性测试夹具：方法签名保留 extends/super 通配符，
 * 返回值提供具体参数化类型。由真实 javac 编译为 Java 8 class。
 */
public class AGenericVariance {
    public static AGenericBox<String> stringBox() {
        return new AGenericBox<String>("s");
    }

    public static AGenericBox<Object> objectBox() {
        return new AGenericBox<Object>(new Object());
    }

    public static AGenericBox<? extends String> extendsStringBox() {
        return new AGenericBox<String>("s");
    }

    public static AGenericBox<? super String> superStringBox() {
        return new AGenericBox<String>("s");
    }

    public static AGenericPair<String, String> stringPair() {
        return new AGenericPair<String, String>("l", "r");
    }

    public static AGenericMapperBox<String, String> stringStringMapper() {
        return new AGenericMapperBox<String, String>("s");
    }

    public static AGenericMapperBox<String, Object> stringObjectMapper() {
        return new AGenericMapperBox<String, Object>("s");
    }

    public static AGenericMapperBox<? super String, String> superStringMapper() {
        return new AGenericMapperBox<String, String>("s");
    }

    public static void acceptExtendsObject(AGenericBox<? extends Object> box) {
    }

    public static void acceptExtendsString(AGenericBox<? extends String> box) {
    }

    public static void acceptExtendsPair(AGenericBox<? extends AGenericPair> box) {
    }

    public static void acceptSuperString(AGenericBox<? super String> box) {
    }

    public static void acceptSuperPair(AGenericBox<? super AGenericPair> box) {
    }

    public static void acceptObjectBox(AGenericBox<Object> box) {
    }

    public static void acceptStringBox(AGenericBox<String> box) {
    }

    public static void acceptStringId(AGenericId<String> id) {
    }

    public static void acceptStringPair(AGenericPair<String, String> pair) {
    }

    public static void acceptObjectPair(AGenericPair<String, Object> pair) {
    }
}
