package java.lang;

import java.io.Serializable;

/* csgv 最小 Float：仅支撑装箱推断生成的 valueOf 与测试取值。 */
public final class Float extends Number implements Serializable {
    private final float value;

    public Float(float value) {
        this.value = value;
    }

    public static Float valueOf(float value) {
        return new Float(value);
    }

    public float floatValue() {
        return value;
    }
}
