package java.lang;

/* Error 根类：Exception 之外的另一个 Throwable 分支，非受检异常。 */
public class Error extends Throwable {
    public Error() {
    }

    public Error(String message) {
        super(message);
    }
}