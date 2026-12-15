package java.lang;

/* 教学简化：真实 Java 里 AssertionError 继承 Error；此处仍挂在 RuntimeException 下 */
public class AssertionError extends RuntimeException {
    public AssertionError() {
    }

    public AssertionError(String message) {
        super(message);
    }
}