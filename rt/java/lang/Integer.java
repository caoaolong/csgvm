package java.lang;

import java.io.Serializable;

/* 教学运行时最小 Integer：仅支撑泛型装箱推断生成的 valueOf 调用与测试取值。
   真实 JDK 运行时使用核心库中的同名类，本文件只进入 csgv bootstrap。 */
public final class Integer extends Number implements Serializable {
    private final int value;

    public Integer(int value) {
        this.value = value;
    }

    public static Integer valueOf(int value) {
        return new Integer(value);
    }

    public int intValue() {
        return value;
    }
}
