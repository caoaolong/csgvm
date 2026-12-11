/* 教学简化：Java 中 AssertionError 继承 Error；此处挂在 RuntimeException 下 */
public class AssertionError extends RuntimeException {
    public AssertionError() {
    }
}
