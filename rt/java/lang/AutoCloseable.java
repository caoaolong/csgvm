package java.lang;

/* try-with-resources 的资源基础接口。 */
public interface AutoCloseable {
    void close() throws Exception;
}