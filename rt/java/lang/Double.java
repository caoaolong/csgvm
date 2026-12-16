package java.lang;

import java.io.Serializable;

/* csgv 最小 Double：仅支撑装箱推断生成的 valueOf 与测试取值。 */
public final class Double extends Number implements Serializable {
    private final double value;

    public Double(double value) {
        this.value = value;
    }

    public static Double valueOf(double value) {
        return new Double(value);
    }

    public double doubleValue() {
        return value;
    }
}
