package java.lang;

/* Throwable 的源码形态。csgv 不链接真实 JDK：这个类由 csgc 编译后落在
   build/rt/bootstrap/java/lang/，由 Bootstrap 加载（java/* 只允许引导类加载器定义）。 */
public class Throwable {
    String msg;   /* 包内可见：各子类的构造器通过 super(message) 写入 */

    public Throwable() {
    }

    public Throwable(String message) {
        this.msg = message;
    }

    public String getMessage() {
        return msg;
    }
}