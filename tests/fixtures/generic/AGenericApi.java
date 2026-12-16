/*
 * 该夹具由真实 javac 编译为 AGenericApi.class 后随测试提交。
 * csgc 自身暂不支持声明泛型类型参数，因此不能像其他 A* 辅助类一样由测试脚本编译。
 */
public class AGenericApi {
    public static <T> T identity(T value) {
        return value;
    }

    public <T> T echo(T value) {
        return value;
    }
}
