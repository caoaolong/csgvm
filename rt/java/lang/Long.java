package java.lang;

import java.io.Serializable;

/* csgv 最小 Long：仅支撑装箱推断生成的 valueOf 与测试取值。 */
public final class Long extends Number implements Serializable {
    private final long value;

    public Long(long value) {
        this.value = value;
    }

    public static Long valueOf(long value) {
        return new Long(value);
    }

    public long longValue() {
        return value;
    }
}
