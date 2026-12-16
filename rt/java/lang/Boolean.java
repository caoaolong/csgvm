package java.lang;

import java.io.Serializable;

/* csgv 最小 Boolean：仅支撑装箱推断生成的 valueOf 与测试取值。 */
public final class Boolean implements Serializable {
    private final boolean value;

    public Boolean(boolean value) {
        this.value = value;
    }

    public static Boolean valueOf(boolean value) {
        return new Boolean(value);
    }

    public boolean booleanValue() {
        return value;
    }
}
