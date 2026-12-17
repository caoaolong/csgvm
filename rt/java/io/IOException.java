package java.io;

/* java.io 受检异常基类（教学最小实现）。 */
public class IOException extends Exception {
    public IOException() {
    }

    public IOException(String message) {
        super(message);
    }
}