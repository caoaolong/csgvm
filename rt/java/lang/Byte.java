package java.lang;

import java.io.Serializable;

/* csgv 最小 Byte：仅支撑装箱推断生成的 valueOf 与测试取值。 */
public final class Byte extends Number implements Serializable {
    private final byte value;

    public Byte(byte value) {
        this.value = value;
    }

    public static Byte valueOf(byte value) {
        return new Byte(value);
    }

    public byte byteValue() {
        return value;
    }
}
